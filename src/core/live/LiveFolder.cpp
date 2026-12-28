#include "core/live/LiveFolder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <system_error>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#endif

#include <juce_core/juce_core.h>

#include "core/Version.h"
#include "core/commands/CommandError.h"
#include "core/live/LiveShortcut.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/util/AppPaths.h"
#include "core/util/DetachedProcess.h"
#include "core/util/Files.h"

namespace maxdaw::live {

namespace {

constexpr std::int64_t kKeepMs = 7LL * 24 * 60 * 60 * 1000;
constexpr std::size_t kTellingName = 3;  // scripts call every project "k"
constexpr std::uintmax_t kMaxAudioBytes = 4ull << 30;
constexpr std::uintmax_t kMaxRecordingBytes = 2ull << 30;
constexpr std::uintmax_t kMinFreeBytes = 5ull << 30;  // of the disk: below it only the newest mixes stay
constexpr std::size_t kKeepApps = 2;
constexpr std::int64_t kCleanEveryMs = 24LL * 60 * 60 * 1000;
constexpr int kWriteTries = 10;
constexpr auto kWriteAgain = std::chrono::milliseconds(20);
// A host without a song's name ended that long ago: the next words are about something new.
constexpr std::int64_t kSameWorkMs = 15LL * 60 * 1000;
// The window looks for requests five times a second; one that closes has files to delete first.
constexpr std::int64_t kAnswersMs = 10000;
#if defined(_WIN32)
constexpr const char* kWindowProgram = "MaxDaw Live.exe";
#else
constexpr const char* kWindowProgram = "maxdaw-live";
#endif

std::filesystem::path hostFile(long long pid) { return directory() / "hosts" / (std::to_string(pid) + ".json"); }
std::filesystem::path viewerFile() { return directory() / "viewer.json"; }
std::filesystem::path settingsFile() { return directory() / "settings.json"; }
std::filesystem::path requestsDirectory() { return directory() / "requests"; }
std::filesystem::path cleanedFile() { return directory() / "cleaned"; }

std::string lower(const std::string& text) { return files::lowerCase(juce::String::fromUTF8(text.c_str()).trim().toStdString()); }

// newId() gives a name of three numbers.
bool isOurName(const std::filesystem::path& file) {
  const juce::StringArray numbers = juce::StringArray::fromTokens(juce::String::fromUTF8(files::toUtf8(file.stem()).c_str()), "-", {});
  return numbers.size() == 3 && std::all_of(numbers.begin(), numbers.end(), [](const juce::String& one) { return one.isNotEmpty() && one.containsOnly("0123456789"); });
}

std::string capitalised(const std::string& text) {
  const juce::String all = juce::String::fromUTF8(text.c_str());
  return files::upperCase(all.substring(0, 1).toStdString()) + all.substring(1).toStdString();
}

std::string lockName(const char* what) {
  return std::string("MaxDaw") + what + ":" + std::to_string(std::hash<std::string>{}(files::toUtf8(directory())));
}

// instanceNameForProject() ends with a number made of the folder: "Demo-63474b".
bool endsWithFolderNumber(const std::string& instance, std::string::size_type dash) {
  const std::string last = instance.substr(dash + 1);
  return last.size() == 6 && last.find_first_not_of("0123456789abcdef") == std::string::npos && last.find_first_of("0123456789") != std::string::npos;
}

std::mutex identityMutex;
std::optional<Identity> ownIdentity;

// An audio file that is described by the .json next to it or, for `said`, in another folder.
struct AudioFile {
  std::filesystem::path audio;
  std::filesystem::path description;
  std::int64_t at = 0;
  std::uintmax_t bytes = 0;
  std::string mixOf;  // first key of the song it is a mix of
};

void removeOldAudio(std::vector<AudioFile> all, std::uintmax_t limit) {
  std::sort(all.begin(), all.end(), [](const AudioFile& a, const AudioFile& b) { return a.at > b.at; });
  std::set<std::string> songsWithMix;
  std::vector<AudioFile> last;  // the newest mix of each song
  std::vector<AudioFile> others;
  for (AudioFile& one : all) {
    const bool newestMix = !one.mixOf.empty() && songsWithMix.insert(one.mixOf).second;
    (newestMix ? last : others).push_back(std::move(one));
  }
  std::error_code ec;
  const auto space = std::filesystem::space(directory(), ec);
  if (!ec && space.available < kMinFreeBytes) limit = 0;
  std::uintmax_t used = 0;
  for (const AudioFile& one : last) used += one.bytes;
  for (const AudioFile& one : others) {
    used += one.bytes;
    if (used <= limit) continue;
    // One that is being played stays until the next time.
    if (std::filesystem::remove(one.audio, ec)) std::filesystem::remove(one.description, ec);
  }
}

}  // namespace

std::filesystem::path directory() {
  const std::string chosen = environmentVariable("MAXDAW_LIVE_DIR");
  return chosen.empty() ? userDataDirectory() / "live" : files::fromUtf8(chosen);
}

bool isUsersDirectory() { return folderKey(directory()) == folderKey(userDataDirectory() / "live"); }

bool enabled() { return environmentVariable("MAXDAW_LIVE") != "off"; }

std::int64_t nowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::int64_t modifiedMs(const std::filesystem::path& file) {
  std::error_code ec;
  const auto time = std::filesystem::last_write_time(file, ec);
  if (ec) return 0;
  const auto age = std::filesystem::file_time_type::clock::now() - time;
  return nowMs() - std::chrono::duration_cast<std::chrono::milliseconds>(age).count();
}

json readObject(const std::filesystem::path& file) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(file, ec)) return json::object();
  try {
    json content = json::parse(files::readText(file), nullptr, /*allow_exceptions=*/false);
    if (content.is_object()) return content;
  } catch (const CommandError&) {
  }
  return json::object();
}

void writeObject(const std::filesystem::path& file, const json& content) {
  files::createDirectories(file.parent_path());
  const std::string text = content.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
  for (int left = kWriteTries;; --left) {
    try {
      files::writeTextAtomic(file, text);
      return;
    } catch (const CommandError&) {
      std::error_code ec;
      if (left <= 1 || !std::filesystem::exists(file, ec)) throw;
    }
    std::this_thread::sleep_for(kWriteAgain);
  }
}

std::vector<std::filesystem::path> jsonFiles(const std::filesystem::path& folder) {
  std::vector<std::filesystem::path> found;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
    if (it->path().extension() == ".json") found.push_back(it->path());
  std::sort(found.begin(), found.end());
  return found;
}

// --- whose song ------------------------------------------------------------------------

std::vector<std::string> Identity::heardAs() const {
  std::vector<std::string> all = keys;
  all.insert(all.end(), awaited.begin(), awaited.end());
  if (const std::string named = "song:" + lower(title); title.size() >= kTellingName && std::find(all.begin(), all.end(), named) == all.end()) all.push_back(named);
  return all;
}

bool Identity::shares(const std::vector<std::string>& others) const {
  return std::any_of(keys.begin(), keys.end(), [&](const std::string& key) { return std::find(others.begin(), others.end(), key) != others.end(); });
}

Identity identityFromNames(const std::string& instance, const std::string& song) {
  Identity out;
  out.instance = instance;
  out.song = juce::String::fromUTF8(song.c_str()).trim().toStdString();
  const auto dash = instance.rfind('-');
  const bool hasPieces = dash != std::string::npos && dash > 0 && dash + 1 < instance.size();
  const bool ofFolder = hasPieces && endsWithFolderNumber(instance, dash);
  const bool hasPart = hasPieces && !ofFolder;
  if (hasPart) out.part = capitalised(instance.substr(dash + 1));
  if (!out.song.empty()) {
    out.keys = {"song:" + lower(out.song)};
    out.title = out.song;
    // "lofi-beat" is all of "Lofi Beat".
    if (juce::String(instance).replaceCharacter('-', ' ').equalsIgnoreCase(juce::String::fromUTF8(out.song.c_str()))) out.part.clear();
    if (!hasPieces && instance != kDefaultInstanceName && lower(instance) != lower(out.song)) out.part = capitalised(instance);
    return out;
  }
  if (ofFolder) {
    out.keys = {"instance:" + lower(instance)};
    out.title = juce::String(instance.substr(0, dash)).replaceCharacter('-', ' ').toStdString();
    return out;
  }
  const std::string shared = hasPart ? instance.substr(0, dash) : instance;
  out.keys = {"instance:" + lower(shared)};
  const std::string words = shared.substr(0, shared.find_last_not_of('-') + 1);
  const auto before = words.rfind('-');
  out.title = capitalised(before == std::string::npos ? words : words.substr(before + 1));
  if (out.title.empty()) out.title = capitalised(instance);
  // So that whoever names the song ("Samuel") means this one.
  if (hasPart && out.title.size() >= kTellingName) out.keys.push_back("song:" + lower(out.title));
  return out;
}

bool onlyKnownBy(const std::vector<std::string>& keys, const std::vector<std::string>& names) {
  return !keys.empty() && std::all_of(keys.begin(), keys.end(), [&](const std::string& key) { return std::find(names.begin(), names.end(), key) != names.end(); });
}

bool isProjectKey(const std::string& key) { return key.rfind("project:", 0) == 0 || key.find('@') != std::string::npos; }

std::string folderKey(const std::filesystem::path& folder) {
  if (folder.empty()) return {};
  // Asked for all the time, and a drive that went away must not hold anybody up; nor may the
  // key of a song change then.
  static std::mutex mutex;
  static std::map<std::filesystem::path, std::string> known;
  const std::lock_guard<std::mutex> lock(mutex);
  std::string& key = known[folder];
  if (key.empty()) {
    std::error_code ec;
    const std::filesystem::path real = std::filesystem::weakly_canonical(folder, ec);
    key = files::nameKey(ec ? folder : real);
  }
  return key;
}

bool sameInstances(const std::string& a, const std::string& b) {
  std::error_code ec;
  return a == b || std::filesystem::equivalent(files::fromUtf8(a), files::fromUtf8(b), ec);
}

Identity identityOfProject(Identity base, const std::filesystem::path& folder, const std::string& name) {
  if (!base.song.empty() || folder.empty()) return base;
  base.keys.insert(base.keys.begin(), "project:" + folderKey(folder));
  if (!name.empty() && name.size() < kTellingName) return base;  // "k": the names say more
  const std::string called = name.empty() ? files::toUtf8(folder.filename()) : name;
  const std::string about = lower(base.title);
  if (about.size() < kTellingName || lower(name + "\n" + files::toUtf8(folder)).find(about) == std::string::npos)
    std::erase_if(base.keys, [](const std::string& key) { return !isProjectKey(key); });
  else if (!base.part.empty() && lower(called) != about)
    return base;
  base.title = called;
  base.part.clear();
  return base;
}

bool isSongItself(const std::string& project, const std::string& song) { return song.empty() ? project.size() >= kTellingName : lower(project) == lower(song); }

Identity withSong(Identity base, const std::string& song) {
  Identity out = identityFromNames(base.instance, song);
  if (out.song.empty()) return base;
  // What is known of this very project belongs to the song. A family of instances ("ni-samuel")
  // does when it is named after it; another one may have recorded other songs before.
  const bool family = std::find(base.keys.begin(), base.keys.end(), out.keys.front()) != base.keys.end();
  for (const std::string& key : base.keys)
    if (key != out.keys.front() && (family || isProjectKey(key))) out.keys.push_back(key);
  out.awaited = base.awaited;
  return out;
}

Identity identityOf(const std::string& instance, const std::filesystem::path& instances, const std::string& song) {
  Identity named = identityFromNames(instance, song);
  if (!named.song.empty()) return named;
  // The one that wrote last; a day of work leaves hundreds of files, so the others stay closed.
  std::vector<std::pair<std::int64_t, std::filesystem::path>> written;
  for (const auto& file : jsonFiles(directory() / "hosts")) written.emplace_back(modifiedMs(file), file);
  std::sort(written.begin(), written.end(), std::greater<>());
  std::int64_t foundAt = 0;
  long long foundStart = 0;
  for (const auto& [at, file] : written) {
    if (foundAt != 0 && at < foundAt) break;
    const json host = readObject(file);
    if (valueOr(host, "instance", std::string()) != instance || !sameInstances(valueOr(host, "instances", std::string()), files::toUtf8(instances))) continue;
    const auto keys = valueOr(host, "keys", std::vector<std::string>());
    if (keys.empty()) continue;
    const bool nameless = std::any_of(keys.begin(), keys.end(), [](const std::string& key) { return key.rfind("instance:", 0) == 0 && key.find('@') != std::string::npos; });
    if (nameless && at < nowMs() - kSameWorkMs && !isSameProcess(valueOr(host, "pid", 0LL), valueOr(host, "startedAt", 0LL))) break;
    // Of two that wrote in the same moment, the one that started last.
    const long long started = valueOr(host, "startedAt", 0LL);
    if (foundAt != 0 && started <= foundStart) continue;
    foundAt = at;
    foundStart = started;
    named.keys = keys;
    named.title = valueOr(host, "title", named.title);
    named.part = valueOr(host, "part", named.part);
    named.song = valueOr(host, "song", named.song);
    named.awaited = valueOr(host, "awaited", std::vector<std::string>());
  }
  return named;
}

void setIdentity(Identity identity) {
  const std::lock_guard<std::mutex> lock(identityMutex);
  ownIdentity = std::move(identity);
}

Identity identity() {
  {
    const std::lock_guard<std::mutex> lock(identityMutex);
    if (ownIdentity) return *ownIdentity;
  }
  return identityFromNames(resolveInstanceName({}), environmentVariable("MAXDAW_SONG"));
}

// --- the window ------------------------------------------------------------------------

std::string viewerLockName() { return lockName("Live"); }

void writeViewer(bool sound) {
  const long long pid = currentProcessId();
  writeObject(viewerFile(), {{"pid", pid}, {"startedAt", processStartTime(pid)}, {"version", kVersion}, {"sound", sound}});
}

void removeViewer() {
  std::error_code ec;
  std::filesystem::remove(viewerFile(), ec);
}

namespace {

bool runs(const json& viewer) {
  const auto pid = valueOr(viewer, "pid", 0LL);
  return pid != 0 && isSameProcess(pid, valueOr(viewer, "startedAt", 0LL));
}

}  // namespace

bool viewerRuns() { return runs(readObject(viewerFile())); }

std::string viewerVersion() {
  const json content = readObject(viewerFile());
  return runs(content) ? valueOr(content, "version", std::string()) : std::string();
}

std::filesystem::path request(const json& what) {
  std::filesystem::path file = requestsDirectory() / (newId() + ".json");
  writeObject(file, what);
  return file;
}

std::vector<json> takeRequests() {
  std::vector<json> all;
  for (const auto& file : jsonFiles(requestsDirectory())) {
    json content = readObject(file);
    const bool old = modifiedMs(file) < nowMs() - 60000;  // asked of a window that never came
    std::error_code ec;
    if (std::filesystem::remove(file, ec) && !old && !content.empty()) all.push_back(std::move(content));
  }
  return all;
}

bool isWindowProgram() {
  return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFileName().equalsIgnoreCase(kWindowProgram);
}

void startWindow(bool automatic, bool sameEnvironment) {
  if (viewerRuns()) return;
  std::error_code ec;
#if defined(_WIN32)
  std::filesystem::path host = executableDirectory() / "maxdaw-host.exe";
  if (!std::filesystem::is_regular_file(host, ec)) host = executableDirectory() / "MaxDaw-App.exe";
#else
  std::filesystem::path host = executableDirectory() / "maxdaw-host";
#endif
  const auto bytes = std::filesystem::file_size(host, ec);
  if (ec) throw CommandError(errc::notFound, "No maxdaw-host in " + files::toUtf8(executableDirectory()), "Install MaxDaw again: its files belong together.");
  const std::int64_t made = std::filesystem::last_write_time(host, ec).time_since_epoch().count();
  const std::filesystem::path apps = directory() / "app";
  const std::filesystem::path program = apps / (std::string(kVersion) + "-" + juce::String::toHexString(static_cast<juce::int64>(made ^ static_cast<std::int64_t>(bytes))).toStdString()) / kWindowProgram;
  if (!std::filesystem::is_regular_file(program, ec)) {
    files::createDirectories(program.parent_path());
    // Two hosts may do this at the same moment; whoever is first gives it its name.
    const std::filesystem::path copy = program.parent_path() / (newId() + ".tmp");
    files::copyFile(host, copy);
    if (!files::renameNoReplace(copy, program)) std::filesystem::remove(copy, ec);
  }
  std::filesystem::last_write_time(program.parent_path(), std::filesystem::file_time_type::clock::now(), ec);
  try {
    installOpener();
  } catch (const CommandError&) {
    // Then the human can neither pin the window nor have an icon for it; they see it all the same.
  }

  EnvironmentChanges environment;
  if (!sameEnvironment)
    for (const char* variable : {"MAXDAW_AUDIO", "MAXDAW_DATA_DIR", "MAXDAW_MEDIA_DIR", "MAXDAW_INSTANCE", "MAXDAW_AUTHOR", "MAXDAW_AUTHOR_KIND", "MAXDAW_SONG"})
      environment.push_back({variable, std::nullopt});
  environment.push_back({"MAXDAW_LIVE_DIR", files::toUtf8(std::filesystem::absolute(directory(), ec))});
  std::vector<std::string> arguments = {"--live"};
  if (automatic) arguments.push_back("--automatic");
  if (!spawnDetached(program, arguments, directory(), environment))
    throw CommandError(errc::io, "MaxDaw Live could not be started: " + files::toUtf8(program), "Try again; an antivirus program may have held the file.");
}

bool showWindow(bool byHuman, bool sameEnvironment) {
  changeSettings([](Settings& settings) { settings.closedAt = 0; });
#if defined(_WIN32)
  // The human's click gives this process the right to put a window in front; pass it on.
  if (byHuman) AllowSetForegroundWindow(ASFW_ANY);
#endif
  const std::filesystem::path asked = request({{"do", "show"}, {"by", byHuman ? "human" : "agent"}});
  // One that the human has closed a moment ago still runs, but takes no request any more.
  for (const std::int64_t since = nowMs(); viewerRuns();) {
    std::error_code ec;
    if (!std::filesystem::exists(asked, ec)) return false;
    if (nowMs() - since > kAnswersMs)
      throw CommandError(errc::state, "The window of MaxDaw Live that is open does not answer",
                         "It comes to the front as soon as it can. If it does not, end MaxDaw Live.exe in the Task Manager and open it again.");
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  startWindow(/*automatic=*/!byHuman, sameEnvironment);
  return true;
}

bool onHumansDesktop() {
#if defined(_WIN32)
  wchar_t name[64] = {};
  DWORD needed = 0;
  return GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, name, sizeof(name), &needed) != 0 && std::wstring(name) == L"Default";
#else
  return true;
#endif
}

Settings settings(const Settings& known) {
  const json content = readObject(settingsFile());
  Settings out = known;
  out.automatic = valueOr(content, "automatic", out.automatic);
  out.sound = valueOr(content, "sound", out.sound);
  out.withSong = valueOr(content, "withSong", out.withSong);
  out.volume = std::clamp(valueOr(content, "volume", out.volume), 0.0, 1.0);
  out.onTop = valueOr(content, "onTop", out.onTop);
  out.bounds = valueOr(content, "bounds", out.bounds);
  out.closedAt = valueOr(content, "closedAt", out.closedAt);
  return out;
}

void changeSettings(const std::function<void(Settings&)>& change, const Settings& known) {
  juce::InterProcessLock lock(lockName("LiveSettings"));
  const juce::InterProcessLock::ScopedLockType hold(lock);
  const auto toJson = [](const Settings& settings) {
    return json{{"automatic", settings.automatic},
                {"sound", settings.sound},
                {"withSong", settings.withSong},
                {"volume", std::clamp(settings.volume, 0.0, 1.0)},
                {"onTop", settings.onTop},
                {"bounds", settings.bounds},
                {"closedAt", settings.closedAt}};
  };
  Settings now = settings(known);
  const json before = toJson(now);
  const json without = toJson(settings());  // `known`
  change(now);
  const json after = toJson(now);
  json content = readObject(settingsFile());  // with those that a later version has written
  // What it lacks and nobody says here stays open: the window knows what the human has chosen.
  for (const auto& [name, value] : after.items())
    if (content.contains(name) || value != before.at(name) || value != without.at(name)) content[name] = value;
  writeObject(settingsFile(), content);
}

// --- files -----------------------------------------------------------------------------

std::filesystem::path recordingsDirectory() { return directory() / "recordings"; }

std::string newId() {
  static std::atomic<unsigned> counter{0};
  const std::string number = std::to_string(++counter);
  return std::to_string(nowMs()) + "-" + std::to_string(currentProcessId()) + "-" + std::string(number.size() < 6 ? 6 - number.size() : 0, '0') + number;
}

void cleanDaily() {
  if (nowMs() - modifiedMs(cleanedFile()) >= kCleanEveryMs) clean();
}

void clean() {
  std::error_code ec;
  const std::int64_t oldest = nowMs() - kKeepMs;
  try {
    files::createDirectories(directory());
    files::writeTextAtomic(cleanedFile(), std::to_string(nowMs()));
  } catch (const CommandError&) {
    // Done again sooner than needed.
  }
  const auto isNumber = [](const std::string& text) { return !text.empty() && text.find_first_not_of("0123456789") == std::string::npos; };
  for (const auto& file : jsonFiles(directory() / "hosts")) {
    if (modifiedMs(file) >= oldest || !isNumber(files::toUtf8(file.stem()))) continue;
    const json host = readObject(file);
    if (isSameProcess(valueOr(host, "pid", 0LL), valueOr(host, "startedAt", 0LL))) continue;
    std::filesystem::remove(directory() / "projects" / file.filename(), ec);
    std::filesystem::remove(file, ec);
  }
  for (const auto& file : jsonFiles(directory() / "messages"))
    if (const std::string name = files::toUtf8(file.stem()); name.front() == 'm' && isNumber(name.substr(1)) && modifiedMs(file) < oldest) std::filesystem::remove(file, ec);
  for (const auto& file : jsonFiles(requestsDirectory()))
    if (isOurName(file) && modifiedMs(file) < oldest) std::filesystem::remove(file, ec);

  const auto audioOf = [&](const std::filesystem::path& description, const std::filesystem::path& folder) {
    const json content = readObject(description);
    AudioFile one;
    one.description = description;
    one.at = valueOr(content, "at", static_cast<long long>(modifiedMs(description)));
    const std::string name = valueOr(content, "audio", std::string());
    if (!name.empty()) one.audio = folder / files::fromUtf8(name).filename();
    one.bytes = one.audio.empty() ? 0 : std::filesystem::file_size(one.audio, ec);
    if (ec) one.bytes = 0;
    const auto keys = valueOr(content, "keys", std::vector<std::string>());
    if (valueOr(content, "mix", false) && !keys.empty()) one.mixOf = keys.front();
    return one;
  };
  const auto cleanFolder = [&](const std::filesystem::path& descriptions, const std::filesystem::path& audio, std::uintmax_t limit) {
    std::vector<AudioFile> all;
    std::set<std::filesystem::path> named;
    std::set<std::filesystem::path> unreadable;  // just now
    for (const auto& file : jsonFiles(descriptions)) {
      if (!isOurName(file)) continue;
      AudioFile one = audioOf(file, audio);
      if (one.at < oldest) {
        if (one.audio.empty() || std::filesystem::remove(one.audio, ec) || !std::filesystem::exists(one.audio, ec)) std::filesystem::remove(file, ec);
        continue;
      }
      if (one.audio.empty()) {
        if (readObject(file).empty()) unreadable.insert(file.stem());
        continue;
      }
      named.insert(one.audio.filename());
      all.push_back(std::move(one));
    }
    // What nobody describes: its host ended in the middle of it.
    for (std::filesystem::directory_iterator it(audio, ec), end; !ec && it != end; it.increment(ec))
      if (it->path().extension() != ".json" && isOurName(it->path()) && named.count(it->path().filename()) == 0 && unreadable.count(it->path().stem()) == 0 &&
          modifiedMs(it->path()) < nowMs() - 3600000) {
        std::error_code ignored;
        std::filesystem::remove(it->path(), ignored);
      }
    removeOldAudio(std::move(all), limit);
  };
  cleanFolder(recordingsDirectory(), recordingsDirectory(), kMaxRecordingBytes);
  cleanFolder(directory() / "said", directory() / "audio", kMaxAudioBytes);

  std::vector<std::filesystem::path> apps;
  for (std::filesystem::directory_iterator it(directory() / "app", ec), end; !ec && it != end; it.increment(ec))
    if (it->is_directory(ec)) apps.push_back(it->path());
  std::sort(apps.begin(), apps.end(), [](const auto& a, const auto& b) { return modifiedMs(a) > modifiedMs(b); });
  // One that runs cannot be removed, and stays.
  for (std::size_t i = kKeepApps; i < apps.size(); ++i) std::filesystem::remove_all(apps[i], ec);
}

}  // namespace maxdaw::live
