#include "core/session/MediaFolder.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <system_error>
#include <utility>

#include <juce_core/juce_core.h>

#if defined(_WIN32)
#include <windows.h>
#endif

#include "core/Version.h"
#include "core/commands/CommandError.h"
#include "core/session/ProjectFolder.h"
#include "core/util/AppPaths.h"
#include "core/util/AppSettings.h"
#include "core/util/Files.h"
#include "core/util/FolderIdentity.h"
#include "core/util/Git.h"

namespace maxdaw::media {

namespace {

constexpr const char* kRootSetting = "mediaRoot";
constexpr const char* kFormerRootsSetting = "formerMediaRoots";
constexpr std::size_t kMaxFormerRoots = 16;
constexpr std::string_view kForbidden = "<>:\"/\\|?*";
constexpr std::size_t kMaxIdBytes = 200;
constexpr int kLockWaitMs = 3000;

bool isPlainNameChar(char c) {
  return static_cast<unsigned char>(c) >= 0x20 && kForbidden.find(c) == std::string_view::npos;
}

std::filesystem::path rootInSettings(const json& settings) {
  const auto it = settings.find(kRootSetting);
  return it != settings.end() && it->is_string() ? files::fromUtf8(it->get<std::string>()) : std::filesystem::path();
}

bool sameFolder(const std::filesystem::path& a, const std::filesystem::path& b) {
  std::error_code ec;
  return a.lexically_normal() == b.lexically_normal() || (std::filesystem::equivalent(a, b, ec) && !ec);
}

// At most `size` bytes of UTF-8, not cut inside a character.
std::string shortened(std::string text, std::size_t size) {
  if (text.size() <= size) return text;
  while (size > 0 && (static_cast<unsigned char>(text[size]) & 0xC0) == 0x80) --size;
  return text.substr(0, size);
}

// The name of a project's folder as the beginning of an id.
std::string readableName(const std::filesystem::path& projectDirectory) {
  std::string name = files::toUtf8(projectDirectory.lexically_normal().filename());
  std::replace_if(name.begin(), name.end(), [](char c) { return !isPlainNameChar(c); }, '_');
  while (!name.empty() && (name.front() == '.' || name.front() == ' ')) name.erase(name.begin());
  return name.empty() ? std::string("project") : shortened(std::move(name), kMaxIdBytes - 20);
}

std::string sixDigits(std::uint32_t number) {
  char digits[8];
  std::snprintf(digits, sizeof digits, "%06x", static_cast<unsigned>(number & 0xffffffu));
  return digits;
}

std::vector<std::filesystem::path> allRoots(const std::filesystem::path& root, std::vector<std::filesystem::path> former) {
  if (!root.empty()) former.insert(former.begin(), root);
  return former;
}

// Something is in it besides the marker.
bool holdsFiles(const std::filesystem::path& mediaFolder) {
  std::error_code ec;
  std::filesystem::directory_iterator it(mediaFolder, ec);
  for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec))
    if (it->path().filename() != kMarkerFileName) return true;
  return false;
}

bool isUsed(const std::string& id, const std::vector<std::filesystem::path>& roots) {
  std::error_code ec;
  return std::any_of(roots.begin(), roots.end(), [&](const auto& root) { return std::filesystem::exists(root / files::fromUtf8(id), ec); });
}

std::string textIn(const json& object, const char* key) {
  const auto it = object.is_object() ? object.find(key) : object.end();
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// null when there is no such file or it is not JSON.
json readJson(const std::filesystem::path& file) {
  try {
    json content = json::parse(files::readText(file), nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/true);
    return content.is_discarded() ? json() : content;
  } catch (const CommandError&) {
    return {};
  }
}

// --- <project>/.maxdaw/media.json -------------------------------------------------------------

struct Local {
  std::string id;                  // the project's own media folder; "" = not known yet
  std::string song;                // the id in project.json when this was written
  std::vector<std::string> reads;  // Home::reads, and the ids it had before

  bool operator==(const Local&) const = default;
};

std::filesystem::path localFile(const std::filesystem::path& projectDirectory) {
  return projectDirectory / kLocalDir / kLocalFileName;
}

bool isProjectPath(const std::string& read) { return files::fromUtf8(read).is_absolute(); }

Local readLocal(const std::filesystem::path& projectDirectory) {
  const json content = readJson(localFile(projectDirectory));
  // The names become paths, and the folder may come from anybody.
  const auto id = [&](const char* key) {
    std::string text = textIn(content, key);
    return isValidId(text) ? text : std::string();
  };
  Local local{id("id"), id("song"), {}};
  if (const auto reads = content.find("reads"); reads != content.end() && reads->is_array())
    for (const auto& read : *reads)
      if (read.is_string() && (isValidId(read.get<std::string>()) || isProjectPath(read.get<std::string>())))
        local.reads.push_back(read.get<std::string>());
  return local;
}

void writeLocal(const std::filesystem::path& projectDirectory, const Local& local) {
  const std::filesystem::path directory = projectDirectory / kLocalDir;
  files::createDirectories(directory);
#if defined(_WIN32)
  SetFileAttributesW(directory.c_str(), FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN);
#endif
  // Whatever the .gitignore around it says: the folder is of this computer only.
  std::error_code ec;
  if (!std::filesystem::exists(directory / ".gitignore", ec)) files::writeTextAtomic(directory / ".gitignore", "*\n");
  files::writeTextAtomic(localFile(projectDirectory),
                         json{{"id", local.id}, {"song", local.song}, {"reads", local.reads}}.dump(2) + "\n", files::Flush::ToDisk);
}

// --- <media folder>/maxdaw-media.json -----------------------------------------------------------

std::string thisComputer() { return juce::SystemStats::getComputerName().toStdString(); }

struct Marker {
  std::filesystem::path project;  // whose the media folder is
  std::string folder;             // files::folderIdentity() of it
  std::string computer;
  std::filesystem::path from;     // the project that is gone, when it was taken over
  std::int64_t takenOver = std::numeric_limits<std::int64_t>::max();  // TakenOver::at
  bool left = false;              // see leaveBehind()
};

Marker readMarker(const std::filesystem::path& mediaFolder) {
  const json content = readJson(mediaFolder / kMarkerFileName);
  Marker marker{files::fromUtf8(textIn(content, "project")), textIn(content, "folder"), textIn(content, "computer"),
                files::fromUtf8(textIn(content, "from"))};
  if (const auto at = content.find("takenOver"); at != content.end() && at->is_number_integer()) marker.takenOver = at->get<std::int64_t>();
  if (const auto left = content.find("left"); left != content.end() && left->is_boolean()) marker.left = left->get<bool>();
  return marker;
}

void writeMarker(const std::filesystem::path& mediaFolder, const Marker& marker) {
  json content = {{"about", "MaxDaw: the audio and exports of the project in 'project'."},
                  {"project", files::toUtf8(marker.project)},
                  {"computer", marker.computer}};
  if (!marker.folder.empty()) content["folder"] = marker.folder;
  if (!marker.from.empty()) {
    content["from"] = files::toUtf8(marker.from);
    content["takenOver"] = marker.takenOver;
  }
  if (marker.left) content["left"] = true;
  files::createDirectories(mediaFolder);
  files::writeTextAtomic(mediaFolder / kMarkerFileName, content.dump(2) + "\n", files::Flush::ToDisk);
}

// Whether the project in `directory` has to do with the media folder `id`.
bool usesMediaFolder(const std::filesystem::path& directory, const std::string& id) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(directory / kProjectFileName, ec)) return false;
  const json project = readJson(directory / kProjectFileName);
  // One that cannot be read now, for example in the middle of a git merge, keeps its rights.
  if (!project.is_object() || textIn(project, "media") == id) return true;
  const Local local = readLocal(directory);
  return local.id == id || std::find(local.reads.begin(), local.reads.end(), id) != local.reads.end();
}

// The drive (or network share) of `path` is connected.
bool driveIsThere(const std::filesystem::path& path) {
  std::filesystem::path root = path.root_path();
  if (files::toUtf8(path.root_name()).rfind("//", 0) == 0 && !path.relative_path().empty()) root /= *path.relative_path().begin();
  std::error_code ec;
  return std::filesystem::exists(root, ec);
}

struct Claim {
  enum class Whose { Nobodys, Mine, Gone, Others };
  Whose whose = Whose::Nobodys;
  Marker marker;       // as it should be; of a project that is gone, as it was
  bool stale = false;  // it is not written like that
};

// Rule 1 in MediaFolder.h, seen by the project in `directory`, whose identity is `identity`.
Claim claimOn(const std::filesystem::path& mediaFolder, const std::string& id, const std::filesystem::path& directory,
              const std::string& identity) {
  const Marker marker = readMarker(mediaFolder);
  if (!marker.project.is_absolute()) return {};
  const bool here = sameFolder(marker.project, directory);
  const auto mine = [&] {
    const bool stale = !here || marker.left || (!identity.empty() && marker.folder != identity);
    return Claim{Claim::Whose::Mine, {directory, identity, thisComputer(), marker.from, marker.takenOver}, stale};
  };
  const auto others = [&](const std::filesystem::path& project) {
    Claim claim{Claim::Whose::Others, marker, !sameFolder(project, marker.project)};
    if (claim.stale) {
      claim.marker.project = project;
      claim.marker.computer = thisComputer();
    }
    return claim;
  };

  if (!marker.folder.empty()) {
    if (marker.folder == identity) return mine();
    const std::filesystem::path now =
        files::folderIdentity(marker.project) == marker.folder ? marker.project : files::findFolder(marker.folder, marker.project);
    if (!now.empty() && usesMediaFolder(now, id)) return others(now);
  }
  if (here) return mine();
  if (marker.left || usesMediaFolder(marker.project, id)) return others(marker.project);
  // Its drive is not connected, so it may well be there: keep away from its recordings. Not
  // when it is this very folder, whose drive has another letter now, or a path of another
  // computer, which says nothing here.
  if (marker.computer == thisComputer() && !driveIsThere(marker.project))
    return files::nameKey(marker.project.relative_path()) == files::nameKey(directory.relative_path()) ? mine() : others(marker.project);
  return holdsFiles(mediaFolder) ? Claim{Claim::Whose::Gone, marker, false} : Claim{};
}

// --- where a project's files are -------------------------------------------------------------

// The places claimHome() found, for resolve(), which render and playback threads call.
struct KnownHomes {
  std::mutex mutex;
  std::map<std::filesystem::path, Home> byProject;
};
KnownHomes& knownHomes() {
  static KnownHomes homes;
  return homes;
}

// What the folders of the copies of `song` begin with: "<song>-2".
std::string copyPrefix(const std::string& song) { return shortened(song, kMaxIdBytes - 10) + "-"; }

// 2 for "<song>-2".
std::optional<int> copyNumber(const std::string& name, const std::string& song) {
  const std::string prefix = copyPrefix(song);
  const std::string digits = name.rfind(prefix, 0) == 0 ? name.substr(prefix.size()) : std::string();
  // Three at most: "Song-123456" is no copy, but a song with a random id.
  if (digits.empty() || digits.size() > 3 || digits.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
  return std::atoi(digits.c_str());
}

// The names of the media folders of `song` below `roots`: its own, then the copies' in order.
std::vector<std::string> foldersOf(const std::string& song, const std::vector<std::filesystem::path>& roots) {
  if (song.empty()) return {};
  std::set<int> numbers;
  for (const auto& root : roots) {
    std::error_code ec;
    std::filesystem::directory_iterator it(root, ec);
    for (const std::filesystem::directory_iterator end; !ec && it != end; it.increment(ec))
      if (const auto number = copyNumber(files::toUtf8(it->path().filename()), song)) numbers.insert(*number);
  }
  std::vector<std::string> names = {song};
  for (const int number : numbers) names.push_back(copyPrefix(song) + std::to_string(number));
  return names;
}

// What the project in `directory` calls its song, or will when it is saved.
std::string songIn(const std::filesystem::path& directory) {
  const std::string saved = textIn(readJson(directory / kProjectFileName), "media");
  if (isValidId(saved)) return saved;
  const Local local = readLocal(directory);
  return !local.song.empty() ? local.song : local.id;
}

struct Decision {
  Home home;
  Local local;
  bool writeLocal = false;
  std::map<std::filesystem::path, Marker> markers;  // to be written: media folder -> what
  std::vector<std::filesystem::path> reserved;      // its own ones besides home.folder
};

// Only looks. The rules are in MediaFolder.h.
Decision decide(const std::filesystem::path& directory, const std::string& songId, const std::filesystem::path& root,
                const std::string& drawnId, const std::filesystem::path& emptied) {
  using Whose = Claim::Whose;
  const std::vector<std::filesystem::path> roots = allRoots(root, formerRoots());
  const std::string identity = files::folderIdentity(directory);
  const std::int64_t now = juce::Time::currentTimeMillis();
  const WorkTrees trees = otherWorkTrees(directory);
  std::error_code ec;
  Decision result;
  Home& home = result.home;
  home.available = root.empty() || std::filesystem::is_directory(root, ec);

  std::map<std::filesystem::path, Claim> claims;
  const auto claimBelow = [&](const std::filesystem::path& each, const std::string& id) -> const Claim& {
    const std::filesystem::path folder = each / files::fromUtf8(id);
    const auto known = claims.find(folder);
    return known != claims.end() ? known->second : claims.emplace(folder, claimOn(folder, id, directory, identity)).first->second;
  };
  // The nearest marker decides.
  const auto claimOf = [&](const std::string& id) {
    for (const auto& each : roots)
      if (const Claim& claim = claimBelow(each, id); claim.whose != Whose::Nobodys) return claim;
    return Claim{};
  };

  // Its own id.
  const Local known = readLocal(directory);
  Local local = known;
  std::string song = songId;
  if (song.empty() && known.id.empty()) {
    if (!trees.main.empty()) song = songIn(trees.main);
    for (const auto& tree : trees.linked)
      if (song.empty()) song = songIn(tree);
  }
  const auto addRead = [&](const std::string& read, bool first) {
    if (!read.empty() && std::find(local.reads.begin(), local.reads.end(), read) == local.reads.end())
      local.reads.insert(first ? local.reads.begin() : local.reads.end(), read);
  };
  if (!song.empty() && !known.song.empty() && song != known.song && song != known.id) {
    local.id = song;
    addRead(known.id, true);
  }
  if (local.id.empty()) local.id = !song.empty() ? song : !root.empty() ? drawnId : std::string();
  if (local.id.empty() && !root.empty()) local.id = idFromGit(directory);
  if (local.id.empty() && !root.empty()) local.id = newId(directory, root);
  if (!song.empty()) local.song = song;
  if (!root.empty() && claimOf(local.id).whose == Whose::Others) {
    const std::string taken = local.id;
    if (local.song.empty()) local.song = taken;
    const std::string prefix = copyPrefix(local.song);
    // One that is its own already is what this copy got before.
    for (int n = 2;; ++n) {
      local.id = prefix + std::to_string(n);
      if (claimOf(local.id).whose == Whose::Mine || !isUsed(local.id, roots)) break;
    }
    addRead(taken, true);
  }
  addRead(song, false);
  local.reads.erase(std::remove(local.reads.begin(), local.reads.end(), local.id), local.reads.end());

  // Its folder.
  if (!root.empty()) {
    home.folder = root / files::fromUtf8(local.id);
  } else {
    home.folder = directory;
    if (!local.id.empty())
      for (const auto& each : roots) {
        const std::filesystem::path below = each / files::fromUtf8(local.id);
        if (below == emptied || !holdsFiles(below) || claimBelow(each, local.id).whose == Whose::Others) continue;
        home.folder = below;
        break;
      }
  }

  // The places: its own, then the borrowed ones.
  std::vector<std::filesystem::path> borrowed;
  const auto addPlace = [&](const std::filesystem::path& place, bool own) {
    if (place == emptied || std::find(home.places.begin(), home.places.end(), place) != home.places.end() ||
        std::find(borrowed.begin(), borrowed.end(), place) != borrowed.end())
      return;
    (own ? home.places : borrowed).push_back(place);
  };
  const auto noteOriginal = [&](const Claim& claim) {
    if (!home.original.empty() || claim.whose != Whose::Others || claim.marker.left) return;
    // The main worktree is no copy of the others, even when one of them named the song.
    if (trees.main.empty() && std::any_of(trees.linked.begin(), trees.linked.end(), [&](const auto& tree) { return sameFolder(tree, claim.marker.project); }))
      return;
    home.original = claim.marker.project;
  };
  home.places.push_back(home.folder);
  addPlace(directory, true);
  if (!local.id.empty())
    for (const auto& each : roots) {
      const Claim& claim = claimBelow(each, local.id);
      const std::filesystem::path place = each / files::fromUtf8(local.id);
      addPlace(place, claim.whose != Whose::Others);
      noteOriginal(claim);
      if (place != emptied && claim.whose == Whose::Gone) home.takenOver.push_back({place, claim.marker.project, now});
    }
  std::vector<std::string> relatives = local.reads;
  for (const auto& id : foldersOf(!local.song.empty() ? local.song : local.id, roots))
    if (id != local.id && std::find(relatives.begin(), relatives.end(), id) == relatives.end() && isUsed(id, roots)) relatives.push_back(id);
  for (const auto& read : relatives) {
    if (isProjectPath(read)) {
      const std::filesystem::path project = files::fromUtf8(read);
      if (sameFolder(project, directory)) continue;
      addPlace(project, false);
      if (home.original.empty() && std::filesystem::is_regular_file(project / kProjectFileName, ec)) home.original = project;
      continue;
    }
    const bool copiedFrom = std::find(local.reads.begin(), local.reads.end(), read) != local.reads.end();
    for (const auto& each : roots) {
      const Claim& claim = claimBelow(each, read);
      addPlace(each / files::fromUtf8(read), claim.whose == Whose::Mine);
      if (copiedFrom) noteOriginal(claim);
    }
  }
  home.hasRelatives = !relatives.empty();
  if (!trees.main.empty()) addPlace(trees.main, false);
  for (const auto& tree : trees.linked) addPlace(tree, false);
  if (!trees.main.empty())
    for (const auto& place : borrowed) {
      const auto claim = claims.find(place);
      if (sameFolder(claim != claims.end() ? claim->second.marker.project : place, trees.main)) home.ofMainTree.push_back(place);
    }
  home.places.insert(home.places.end(), borrowed.begin(), borrowed.end());
  home.borrowed = std::move(borrowed);

  // What has to be written down.
  for (const auto& [folder, claim] : claims) {
    if (folder == emptied) continue;
    if (claim.stale) result.markers[folder] = claim.marker;
    if (claim.whose != Whose::Mine) continue;
    if (!claim.marker.from.empty()) home.takenOver.push_back({folder, claim.marker.from, claim.marker.takenOver});
    if (folder != home.folder) result.reserved.push_back(folder);
  }
  if (home.folder != directory && home.available)
    if (const Claim& claim = claimBelow(home.folder.parent_path(), local.id); claim.whose != Whose::Mine) {
      TakenOver from;
      if (claim.whose == Whose::Gone)
        from = {home.folder, claim.marker.project, now};
      else if (!home.takenOver.empty())  // a new one too: media.move takes recordings of the project that is gone there
        from = *std::max_element(home.takenOver.begin(), home.takenOver.end(), [](const auto& a, const auto& b) { return a.at < b.at; });
      result.markers[home.folder] = {directory, identity, thisComputer(), from.project, from.at};
    }
  home.id = local.id;
  home.song = !local.song.empty() ? local.song : local.id;
  home.reads = local.reads;
  // Also when project.json says it: an older version of it, checked out with Git, may not.
  result.writeLocal = !(local == known);
  result.local = std::move(local);
  return result;
}

// formerRoots(), read at most once a second.
struct FormerRoots {
  std::mutex mutex;
  std::vector<std::filesystem::path> roots;
  std::optional<std::chrono::steady_clock::time_point> readAt;
};
FormerRoots& formerRootsCache() {
  static FormerRoots cache;
  return cache;
}

std::vector<std::filesystem::path> readFormerRoots() {
  const json settings = readAppSettings();
  const std::filesystem::path current = configuredRoot().path;
  std::vector<std::filesystem::path> roots;
  // One folder is one root, however it is written: a project's folder there would count twice.
  const auto add = [&](const std::filesystem::path& root) {
    if (root.empty() || (!current.empty() && sameFolder(root, current))) return;
    if (std::none_of(roots.begin(), roots.end(), [&](const auto& other) { return sameFolder(root, other); })) roots.push_back(root);
  };
  // MAXDAW_MEDIA_DIR hides the one in the settings, which other hosts may have used.
  add(rootInSettings(settings));
  const auto it = settings.find(kFormerRootsSetting);
  if (it != settings.end() && it->is_array())
    for (const auto& root : *it)
      if (root.is_string()) add(files::fromUtf8(root.get<std::string>()));
  return roots;
}

}  // namespace

Root configuredRoot() {
  const std::string fromEnvironment = environmentVariable("MAXDAW_MEDIA_DIR");
  if (!fromEnvironment.empty()) {
    std::error_code ec;
    const std::filesystem::path given = files::fromUtf8(fromEnvironment);
    const std::filesystem::path absolute = std::filesystem::absolute(given, ec);
    return {ec ? given : absolute.lexically_normal(), "env"};
  }
  const std::filesystem::path root = rootInSettings(readAppSettings());
  if (root.empty()) return {};
  return {root, "settings"};
}

void configureRoot(const std::filesystem::path& root) {
  const json settings = readAppSettings();
  std::vector<std::filesystem::path> former;
  if (const std::filesystem::path previous = rootInSettings(settings); !previous.empty()) former.push_back(previous);
  if (const auto it = settings.find(kFormerRootsSetting); it != settings.end() && it->is_array())
    for (const auto& known : *it)
      if (known.is_string()) former.push_back(files::fromUtf8(known.get<std::string>()));
  json remembered = json::array();
  std::vector<std::filesystem::path> seen = {root};
  for (const auto& candidate : former) {
    if (std::any_of(seen.begin(), seen.end(), [&](const auto& other) { return sameFolder(candidate, other); })) continue;
    if (remembered.size() == kMaxFormerRoots) break;
    seen.push_back(candidate);
    remembered.push_back(files::toUtf8(candidate));
  }
  // First: at no moment is a root known to nobody.
  writeAppSetting(kFormerRootsSetting, remembered.empty() ? json(nullptr) : remembered);
  writeAppSetting(kRootSetting, root.empty() ? json(nullptr) : json(files::toUtf8(root)));
  const std::lock_guard<std::mutex> lock(formerRootsCache().mutex);
  formerRootsCache().readAt.reset();
}

std::vector<std::filesystem::path> formerRoots() {
  FormerRoots& cache = formerRootsCache();
  const std::lock_guard<std::mutex> lock(cache.mutex);
  const auto now = std::chrono::steady_clock::now();
  if (!cache.readAt || now - *cache.readAt > std::chrono::seconds(1)) {
    cache.roots = readFormerRoots();
    cache.readAt = now;
  }
  return cache.roots;
}

std::string idForDirectory(const std::filesystem::path& projectDirectory) {
  const std::string path = files::toUtf8(projectDirectory.lexically_normal());
  // FNV-1a over the path, ASCII case folded: Windows paths differ in case only by accident.
  std::uint32_t hash = 2166136261u;
  for (const char c : path) {
    const char folded = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    hash = (hash ^ static_cast<unsigned char>(folded)) * 16777619u;
  }
  return readableName(projectDirectory) + "-" + sixDigits(hash);
}

std::string idFromGit(const std::filesystem::path& projectDirectory) {
  if (!insideWorkTree(projectDirectory)) return {};
  try {
    const Git git(projectDirectory);
    const Git::Result commits = git.run({"log", "--no-renames", "--diff-filter=A", "--format=%H", "--", kProjectFileName});
    const std::size_t end = commits.out.find_last_not_of("\r\n");
    if (!commits.ok() || end == std::string::npos) return {};
    const std::string commit = commits.out.substr(0, end + 1).substr(commits.out.find_last_of('\n', end) + 1);
    const std::string prefix = git.require({"rev-parse", "--show-prefix"});  // "Songs/Cinzas/", "" at the top
    std::uint32_t hash = 2166136261u;  // FNV-1a
    for (const char c : commit + prefix) hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
    // The top folder of a clone can have any name.
    const std::string name = prefix.empty() ? textIn(json::parse(git.run({"cat-file", "blob", commit + ":" + kProjectFileName}).out, nullptr, false), "name")
                                      : prefix.substr(0, prefix.size() - 1);
    const std::string id = readableName(files::fromUtf8(name)) + "-" + sixDigits(hash);
    return isValidId(id) ? id : std::string();
  } catch (const CommandError&) {
    return {};
  }
}

std::string newId(const std::filesystem::path& projectDirectory, const std::filesystem::path& root) {
  const std::string name = readableName(projectDirectory);
  const std::vector<std::filesystem::path> roots = allRoots(root, formerRoots());
  for (;;) {
    const std::string id = name + "-" + sixDigits(static_cast<std::uint32_t>(juce::Uuid().hash()));
    if (!isUsed(id, roots)) return id;
  }
}

bool isValidId(std::string_view id) {
  if (id.empty() || id.size() > kMaxIdBytes || id.front() == '.' || id.front() == ' ' || id.back() == '.' || id.back() == ' ')
    return false;
  return std::all_of(id.begin(), id.end(), isPlainNameChar);
}

Home claimHome(const std::filesystem::path& projectDirectory, const std::string& songId, const std::filesystem::path& root,
               const std::string& drawnId, const std::filesystem::path& emptied) {
  Decision decision = decide(projectDirectory, songId, root, drawnId, emptied);
  if (decision.writeLocal || !decision.markers.empty()) {
    // Two hosts that open two copies at the same moment must not both find the folder free.
    juce::InterProcessLock lock("MaxDawMediaFolders");
    if (lock.enter(kLockWaitMs)) {
      const std::string drawn = decision.home.song;
      decision = decide(projectDirectory, songId, root, drawn, emptied);
      const auto attempt = [&](const std::filesystem::path& what, const std::function<void()>& write) {
        try {
          write();
          return true;
        } catch (const CommandError& e) {
          juce::Logger::writeToLog("Not written yet: whose media folder " + juce::String::fromUTF8(files::toUtf8(what).c_str()) + " is: " +
                                   juce::String::fromUTF8(e.what()));
          return false;
        }
      };
      if (decision.writeLocal) decision.home.settled = attempt(projectDirectory, [&] { writeLocal(projectDirectory, decision.local); });
      for (const auto& [folder, marker] : decision.markers)
        // That of another folder is only a convenience: the next one who looks finds the same.
        if (!attempt(folder, [&, &to = folder, &what = marker] { writeMarker(to, what); }) && folder == decision.home.folder)
          decision.home.settled = false;
      // What was only reserved below an earlier root, or under an earlier id.
      for (const auto& folder : decision.reserved) removeIfEmpty(folder);
      lock.exit();
    } else {
      decision.home.settled = false;
    }
  }
  const std::lock_guard<std::mutex> guard(knownHomes().mutex);
  knownHomes().byProject[projectDirectory] = decision.home;
  return decision.home;
}

bool isFolderOfSong(const Home& home, const std::filesystem::path& projectDirectory, const std::filesystem::path& folder) {
  const std::string key = files::nameKey(folder);
  if (std::any_of(home.places.begin(), home.places.end(), [&](const auto& place) { return files::nameKey(place) == key; })) return true;
  const std::string name = files::nameKey(folder.filename());
  if (name.empty()) return false;
  const auto isNamedLike = [&](const std::string& id) {
    if (id.empty() || isProjectPath(id)) return false;
    const std::string wanted = files::nameKey(files::fromUtf8(id));
    return name == wanted || copyNumber(name, wanted).has_value();
  };
  return name == files::nameKey(projectDirectory.filename()) || isNamedLike(home.id) ||
         std::any_of(home.reads.begin(), home.reads.end(), isNamedLike);
}

void startHome(const std::filesystem::path& projectDirectory, const std::string& id, const std::vector<std::string>& reads) {
  std::error_code ec;
  std::filesystem::remove(localFile(projectDirectory), ec);
  if (reads.empty()) return;
  try {
    writeLocal(projectDirectory, {id, id, reads});
  } catch (const CommandError& e) {
    juce::Logger::writeToLog("The copy does not know what it was copied from: " + juce::String::fromUTF8(e.what()));
  }
}

void leaveBehind(const std::filesystem::path& mediaFolder) {
  if (!holdsFiles(mediaFolder)) {
    removeIfEmpty(mediaFolder);
    return;
  }
  Marker marker = readMarker(mediaFolder);
  if (!marker.from.empty()) marker.project = std::exchange(marker.from, {});
  marker.folder.clear();
  marker.left = true;
  try {
    writeMarker(mediaFolder, marker);
  } catch (const CommandError& e) {
    juce::Logger::writeToLog("What media.move left still counts as this project's: " + juce::String::fromUTF8(e.what()));
  }
}

void removeIfEmpty(const std::filesystem::path& mediaFolder) {
  if (holdsFiles(mediaFolder)) return;
  std::error_code ec;
  std::filesystem::remove(mediaFolder / kMarkerFileName, ec);
  std::filesystem::remove(mediaFolder, ec);
}

std::filesystem::path resolve(const std::filesystem::path& projectDirectory, const std::filesystem::path& mediaDirectory,
                              std::string_view file) {
  const std::filesystem::path path = files::fromUtf8(file);
  if (path.is_absolute()) return path;
  if (!files::staysInside(file)) return projectDirectory / "(outside the project)" / path.filename();
  std::vector<std::filesystem::path> places;
  {
    const std::lock_guard<std::mutex> guard(knownHomes().mutex);
    const auto known = knownHomes().byProject.find(projectDirectory);
    if (known != knownHomes().byProject.end() && known->second.folder == mediaDirectory) places = known->second.places;
  }
  if (places.empty()) places = {mediaDirectory.empty() ? projectDirectory : mediaDirectory, projectDirectory};
  std::error_code ec;
  for (const auto& place : places)
    if (std::filesystem::path found = (place / path).lexically_normal(); std::filesystem::is_regular_file(found, ec)) return found;
  return (places.front() / path).lexically_normal();
}

void requireAvailable(const std::filesystem::path& mediaDirectory) {
  // <root>/<id>/...: the project's own folder is created on demand, its parent is the
  // root the user chose, which only goes missing with its drive.
  std::error_code ec;
  if (mediaDirectory.empty() || std::filesystem::is_directory(mediaDirectory, ec)) return;
  const std::filesystem::path root = mediaDirectory.parent_path();
  if (std::filesystem::is_directory(root, ec)) return;
  throw CommandError(errc::io, "The media folder " + files::toUtf8(root) + " is not there; is its drive connected?",
                     "Connect the drive, or choose another folder: media.set --root <folder> (media.info lists the drives).");
}

}  // namespace maxdaw::media
