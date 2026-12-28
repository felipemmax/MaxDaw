#include "core/live/LiveView.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <system_error>

#include "core/live/ActivityWords.h"
#include "core/live/Instruments.h"
#include "core/live/Language.h"
#include "core/model/ProjectJson.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/util/Files.h"
#include "core/util/Text.h"

namespace maxdaw::live {

namespace {

constexpr std::size_t kMaxFeed = 400;
constexpr std::size_t kMaxForeignTakes = 20;  // the agents' own files, looked for on disk each time
constexpr std::int64_t kSameTakeMs = 15000;   // a file written longer after it is another take's
constexpr double kWholePart = 0.9;            // of the longest recording of an instrument: all it plays
constexpr double kShortestPart = 0.25;        // of the song; what is shorter was a try
constexpr double kFromStart = 0.01;           // beats
constexpr auto kClockTick = std::chrono::milliseconds(100);
constexpr std::int64_t kSettledMs = 150;
constexpr std::int64_t kUnreadableAgainMs = 1000;
constexpr std::int64_t kLookAnywayMs = 2000;  // a host that was ended from outside changes no file

struct Listed {
  std::filesystem::path path;
  std::filesystem::file_time_type time;
  std::uintmax_t size = 0;
};

// The .json files of a folder by name. The listing says when each was written: asking file by
// file would cost as much as reading them.
std::vector<Listed> listed(const std::filesystem::path& folder) {
  std::vector<Listed> found;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().extension() != ".json") continue;
    std::error_code ignored;
    found.push_back({it->path(), it->last_write_time(ignored), it->file_size(ignored)});
  }
  std::sort(found.begin(), found.end(), [](const Listed& a, const Listed& b) { return a.path < b.path; });
  return found;
}

std::vector<std::filesystem::file_time_type> folderTimes() {
  std::vector<std::filesystem::file_time_type> times;
  for (const std::filesystem::path& folder : {directory() / "hosts", directory() / "projects", directory() / "said", directory() / "messages", recordingsDirectory()}) {
    std::error_code ec;
    times.push_back(std::filesystem::last_write_time(folder, ec));
  }
  return times;
}

bool share(const std::vector<std::string>& a, const std::vector<std::string>& b) {
  return std::any_of(a.begin(), a.end(), [&](const std::string& key) { return std::find(b.begin(), b.end(), key) != b.end(); });
}

bool isSameFile(const std::string& a, const std::string& b) { return a == b || files::nameKey(files::fromUtf8(a)) == files::nameKey(files::fromUtf8(b)); }

template <typename T>
void append(std::vector<T>& to, std::vector<T>& from) {
  to.insert(to.end(), std::make_move_iterator(from.begin()), std::make_move_iterator(from.end()));
}

void newestFirst(std::vector<Take>& takes) {
  std::stable_sort(takes.begin(), takes.end(), [](const Take& a, const Take& b) { return a.at > b.at; });
}

}  // namespace

bool Song::running() const {
  return std::any_of(hosts.begin(), hosts.end(), [](const HostSeen& host) { return host.running; });
}

std::vector<Take> Song::toListenTo() const {
  if (!mixes.empty()) return {mixes.front()};
  if (std::vector<Take> all = together(); !all.empty()) return all;
  if (!recordings.empty()) return {recordings.front()};
  return {};
}

std::vector<Take> Song::together() const {
  std::vector<Take> all = parts;
  std::set<std::string> names;
  std::set<std::string> handed;  // these are not needed any more, whatever their track is called
  for (const Take& part : parts) {
    names.insert(files::lowerCase(part.what));
    handed.insert(files::lowerCase(part.what));
    // The file it was handed over from tells which recording it is.
    const auto from = part.source.empty() ? recordings.end() : std::find_if(recordings.begin(), recordings.end(), [&](const Take& take) { return take.at <= part.at && isSameFile(take.source, part.source); });
    if (from != recordings.end()) names.insert(files::lowerCase(from->what));
  }
  const auto isWhole = [](const Take& take) { return take.alone && !take.what.empty() && take.startBeat < kFromStart && take.endBeat > kFromStart; };
  std::map<std::string, double> longest;
  double song = 0;
  for (const Take& take : recordings) {
    if (!isWhole(take)) continue;
    double& beats = longest[files::lowerCase(take.what)];
    beats = std::max(beats, take.endBeat);
    song = std::max(song, take.endBeat);
  }
  for (const Take& take : recordings) {  // the newest first
    const std::string name = files::lowerCase(take.what);
    if (!isWhole(take) || take.endBeat < longest[name] * kWholePart || longest[name] < song * kShortestPart) continue;
    if (!take.part.empty() && handed.count(files::lowerCase(take.part)) != 0) continue;
    if (names.insert(name).second) all.push_back(take);
  }
  return all;
}

std::int64_t Song::changedAt() const {
  std::int64_t last = 0;
  for (const FeedLine& line : feed)
    if (line.kind == "edit" || line.kind == "sound") last = std::max(last, line.at);
  for (const Take& take : together()) last = std::max(last, take.at);
  return last;
}

const Take* Song::findTake(const std::string& id) const {
  for (const auto* all : {&mixes, &parts, &recordings})
    for (const Take& take : *all)
      if (take.id == id) return &take;
  return nullptr;
}

const Song* View::find(const std::vector<std::string>& keys) const {
  for (const std::string& key : keys)
    for (const Song& song : songs)
      if (std::find(song.keys.begin(), song.keys.end(), key) != song.keys.end()) return &song;
  return nullptr;
}

const json& LiveReader::object(const std::filesystem::path& file, const Stamp& stamp) {
  TextFile& cached = texts_[file];
  cached.used = true;
  if (cached.stamp == stamp && !cached.content.is_null()) return cached.content;
  json content = readObject(file);
  // It is being replaced at this very moment: what was there is still true.
  if (!content.empty()) {
    cached.stamp = stamp;
    cached.content = std::move(content);
  } else if (cached.content.is_null()) {
    static const json nothing = json::object();
    return nothing;
  }
  return cached.content;
}

// The song that has one of the names, made when there is none. Names that so far belonged to
// two songs are found to be one: a project that was saved has its old name and a new one.
Song& LiveReader::songOf(View& view, const std::vector<std::string>& keys, const std::string& title) {
  Song* found = nullptr;
  for (std::size_t i = 0; i < view.songs.size(); ++i) {
    Song& song = view.songs[i];
    if (!share(song.keys, keys)) continue;
    if (found == nullptr) {
      found = &song;
      continue;
    }
    append(found->keys, song.keys);
    append(found->hosts, song.hosts);
    append(found->doing, song.doing);
    append(found->feed, song.feed);
    append(found->mixes, song.mixes);
    append(found->parts, song.parts);
    append(found->recordings, song.recordings);
    append(found->messages, song.messages);
    found->lastWork = std::max(found->lastWork, song.lastWork);
    if (song.saidAt > found->saidAt) {
      found->saidText = song.saidText;
      found->saidNext = song.saidNext;
      found->saidAt = song.saidAt;
      found->step = song.step;
      found->of = song.of;
    }
    view.songs.erase(view.songs.begin() + static_cast<std::ptrdiff_t>(i--));
  }
  if (found == nullptr) found = &view.songs.emplace_back();
  for (const std::string& key : keys)
    if (std::find(found->keys.begin(), found->keys.end(), key) == found->keys.end()) found->keys.push_back(key);
  if (!title.empty()) found->title = title;
  return *found;
}

LiveReader::HostFile LiveReader::parseHost(const json& status) {
  static const json nothing = json::object();
  HostFile out;
  out.keys = valueOr(status, "keys", std::vector<std::string>());
  out.title = valueOr(status, "title", std::string());
  out.startedAt = valueOr(status, "startedAt", 0LL);
  out.ended = status.contains("ended");
  const auto found = status.find("log");
  const json& log = found != status.end() && found->is_object() ? *found : nothing;

  HostSeen& host = out.host;
  host.pid = valueOr(status, "pid", 0LL);
  host.instance = valueOr(status, "instance", std::string());
  host.instances = files::fromUtf8(valueOr(status, "instances", std::string()));
  host.data = files::fromUtf8(valueOr(status, "data", std::string()));
  host.directory = files::fromUtf8(valueOr(status, "dir", std::string()));
  host.media = files::fromUtf8(valueOr(status, "media", std::string()));
  host.project = valueOr(status, "project", std::string());
  host.number = valueOr(status, "number", 0);
  host.part = valueOr(status, "part", std::string());
  host.song = valueOr(status, "song", std::string());
  host.window = valueOr(status, "window", false);
  host.sound = valueOr(status, "sound", false);
  host.startedAt = out.startedAt;
  host.lastWork = valueOr(log, "lastAgentWork", std::int64_t{0});
  host.revision = valueOr(log, "revision", std::uint64_t{0});

  const auto worked = [&](const json& project) {
    const auto span = valueOr(project, "worked", std::vector<std::int64_t>());
    if (span.size() == 2)
      out.worked.push_back({host.instance, files::toUtf8(host.instances), valueOr(project, "keys", std::vector<std::string>()), valueOr(project, "title", std::string()), span[0], span[1]});
  };
  for (const json& project : valueOr(status, "before", json::array())) worked(project);
  worked(status);

  for (const json& event : valueOr(log, "events", json::array())) {
    FeedLine line;
    line.at = valueOr(event, "at", std::int64_t{0});
    line.kind = valueOr(event, "kind", std::string());
    line.by = valueOr(event, "by", std::string());
    line.human = valueOr(event, "byKind", std::string()) == "human";
    if (line.human && line.kind == "comment") continue;  // it is among the messages
    line.text = valueOr(event, "text", std::string());
    line.count = valueOr(event, "count", 1);
    line.tracks = valueOr(event, "tracks", std::vector<std::string>());
    line.clips = valueOr(event, "clips", std::vector<std::string>());
    line.pid = host.pid;
    if (const std::string file = valueOr(event, "file", std::string()); line.kind == "recording" && !file.empty() && !valueOr(event, "silent", false)) {
      Take take;
      take.id = "file:" + file;
      take.kind = valueOr(event, "mix", false) ? Take::Kind::Mix : Take::Kind::Recording;
      take.what = valueOr(event, "what", host.part.empty() ? host.project : host.part);
      take.part = host.part;
      take.by = line.by;
      take.at = line.at;
      take.file = files::fromUtf8(file);
      take.ours = false;
      take.startBeat = valueOr(event, "start", 0.0);
      take.endBeat = valueOr(event, "end", 0.0);
      take.alone = valueOr(event, "alone", !host.part.empty() && !event.contains("what"));
      take.source = file;
      line.file = file;
      out.takes.push_back(std::move(take));
    }
    out.feed.push_back(std::move(line));
  }

  const std::string about = valueOr(status, "about", host.part);
  const auto exported = status.find("export");
  for (const json& work : valueOr(log, "running", json::array())) {
    Doing doing;
    doing.pid = host.pid;
    doing.text = valueOr(work, "text", std::string());
    doing.what = about;
    doing.by = valueOr(work, "by", std::string());
    doing.since = valueOr(work, "since", std::int64_t{0});
    doing.fraction = valueOr(work, "fraction", -1.0);
    if (valueOr(work, "command", std::string()) == "render" && exported != status.end() && valueOr(*exported, "by", std::string()) == doing.by) {
      doing.recording = true;
      doing.fraction = valueOr(*exported, "fraction", -1.0);
      doing.startBeat = valueOr(*exported, "startBeat", 0.0);
      doing.endBeat = valueOr(*exported, "endBeat", 0.0);
      doing.beat = valueOr(*exported, "beat", 0.0);
      doing.what = valueOr(*exported, "what", doing.what);
      if (exported->contains("sounding")) doing.sounding = valueOr(*exported, "sounding", std::vector<std::string>());
      if (const std::string copy = valueOr(*exported, "copy", std::string()); !copy.empty()) {
        Take& take = doing.take;
        take.id = files::toUtf8(files::fromUtf8(copy).filename());
        take.kind = valueOr(*exported, "mix", false) ? Take::Kind::Mix : Take::Kind::Recording;
        take.what = doing.what;
        take.part = host.part;
        take.by = doing.by;
        take.at = doing.since;
        take.file = recordingsDirectory() / files::fromUtf8(take.id + ".part");
        take.growing = true;
        take.alone = valueOr(*exported, "alone", false);
        take.startBeat = doing.startBeat;
        take.endBeat = doing.endBeat;
        take.startSec = valueOr(*exported, "startSec", 0.0);
        take.seconds = valueOr(*exported, "seconds", 0.0);
      }
      // A MaxDaw of before said no more than that it is a mix, which a section can have too.
      doing.ofSong = valueOr(*exported, "ofSong", valueOr(*exported, "mix", false) && familyOf(host.part) == Family::Other);
      if (doing.ofSong) {
        doing.text = say("mixing the song", "mixando a música");
        doing.what.clear();
      }
    }
    out.doing.push_back(std::move(doing));
  }
  return out;
}

void LiveReader::readHosts(View& view) {
  std::vector<HostFile*> rows;
  for (const Listed& file : listed(directory() / "hosts")) {
    HostFile& cached = hosts_[file.path];
    const Stamp stamp{file.time, file.size};
    if (cached.stamp != stamp || cached.host.pid == 0) {
      if (const json status = readObject(file.path); !status.empty()) {
        cached = parseHost(status);
        cached.stamp = stamp;
      }
    }
    cached.used = true;
    if (cached.host.pid != 0 && !cached.keys.empty()) rows.push_back(&cached);
  }
  // The newest title counts.
  std::sort(rows.begin(), rows.end(), [](const HostFile* a, const HostFile* b) { return a->host.lastWork < b->host.lastWork; });
  someRunning_ = false;
  std::map<std::string, std::size_t> lines;  // how many newer ones there are, by the first name
  std::vector<bool> shown(rows.size(), false);
  for (std::size_t i = rows.size(); i-- > 0;) {
    std::size_t& newer = lines[rows[i]->keys.front()];
    shown[i] = newer < kMaxFeed;
    newer += rows[i]->feed.size();
  }
  worked_.clear();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const HostFile& row = *rows[i];
    worked_.insert(worked_.end(), row.worked.begin(), row.worked.end());
    Song& song = songOf(view, row.keys, row.title);
    song.lastWork = std::max(song.lastWork, row.host.lastWork);
    HostSeen host = row.host;
    host.running = !row.ended && isSameProcess(host.pid, row.startedAt);
    host.window = host.running && host.window;
    someRunning_ = someRunning_ || host.running;
    if (host.running) song.doing.insert(song.doing.end(), row.doing.begin(), row.doing.end());
    if (shown[i]) {
      song.feed.insert(song.feed.end(), row.feed.begin(), row.feed.end());
      for (const Take& take : row.takes) (take.kind == Take::Kind::Mix ? song.mixes : song.recordings).push_back(take);
    }
    song.hosts.push_back(std::move(host));
  }
}

std::vector<std::string> LiveReader::meantBy(const Said& said) const {
  if (std::none_of(said.keys.begin(), said.keys.end(), [](const std::string& key) { return key.rfind("song:", 0) == 0; })) return {};
  const std::string name = files::lowerCase(said.title);
  const Worked* next = nullptr;  // the first project of that name that was worked on after it was said
  const Worked* last = nullptr;  // and the last one before
  bool madeHere = false;         // what was handed over, in the one that was open
  std::int64_t here = 0;         // when work on that went on
  std::int64_t elsewhere = 0;    // when that on another one began
  const auto earliest = [](std::int64_t& at, std::int64_t other) { at = at == 0 ? other : std::min(at, other); };
  for (const Worked& one : worked_) {
    const bool wasOpen = share(one.keys, said.beside);
    if (!wasOpen && (one.instance != said.instance || !sameInstances(one.instances, said.instances))) continue;
    // What is handed over was made in it before.
    const bool made = !said.audio.empty() && one.from <= said.at;
    madeHere = madeHere || (wasOpen && made);
    const bool after = one.to > said.at;
    if (after) earliest(wasOpen ? here : elsewhere, std::max(one.from, said.at));
    if (files::lowerCase(one.title) != name || (!said.audio.empty() && !made)) continue;
    if (after && (next == nullptr || one.from < next->from)) next = &one;
    if (!after && (last == nullptr || one.to > last->to)) last = &one;
  }
  if (next != nullptr) return next->keys;
  if (last != nullptr) return last->keys;
  if (madeHere || (here != 0 && (elsewhere == 0 || here <= elsewhere))) return said.beside;
  return elsewhere == 0 ? said.beside : std::vector<std::string>();
}

void LiveReader::readTakes(View& view) {
  for (const Listed& file : listed(recordingsDirectory())) {
    const json& content = object(file.path, {file.time, file.size});
    const auto keys = valueOr(content, "keys", std::vector<std::string>());
    const std::string audio = valueOr(content, "audio", std::string());
    if (keys.empty() || audio.empty()) continue;
    Take take;
    take.id = files::toUtf8(file.path.stem());
    take.kind = valueOr(content, "mix", false) ? Take::Kind::Mix : Take::Kind::Recording;
    take.what = valueOr(content, "what", std::string());
    take.part = valueOr(content, "part", std::string());
    take.by = valueOr(content, "by", std::string());
    take.at = valueOr(content, "at", std::int64_t{0});
    take.file = recordingsDirectory() / files::fromUtf8(audio).filename();
    take.soundFrom = valueOr(content, "soundFrom", 0.0);
    take.soundTo = valueOr(content, "soundTo", 0.0);
    take.seconds = valueOr(content, "seconds", 0.0);
    take.peak = valueOr(content, "peak", 0.0);
    take.startBeat = valueOr(content, "startBeat", 0.0);
    take.endBeat = valueOr(content, "endBeat", 0.0);
    take.startSec = valueOr(content, "startSec", 0.0);
    take.alone = valueOr(content, "alone", false);
    take.source = valueOr(content, "source", std::string());
    std::error_code ec;
    if (!std::filesystem::is_regular_file(take.file, ec)) continue;
    Song& song = songOf(view, keys, {});
    if (song.title.empty()) song.title = valueOr(content, "title", std::string());
    song.lastWork = std::max(song.lastWork, take.at);
    // The agent's own file of it is not needed then.
    for (auto* all : {&song.mixes, &song.recordings})
      std::erase_if(*all, [&](const Take& own) { return !own.ours && own.source == take.source && std::abs(own.at - take.at) < kSameTakeMs; });
    (take.kind == Take::Kind::Mix ? song.mixes : song.recordings).push_back(std::move(take));
  }

  for (const Listed& file : listed(directory() / "said")) {
    const json& content = object(file.path, {file.time, file.size});
    const Said said = saidFromJson(files::toUtf8(file.path.stem()), content);
    if (said.keys.empty()) continue;
    std::vector<std::string> keys = said.keys;
    const std::vector<std::string> meant = meantBy(said);
    keys.insert(keys.end(), meant.begin(), meant.end());
    Song& song = songOf(view, keys, {});
    if (song.title.empty()) song.title = said.title;
    song.lastWork = std::max(song.lastWork, said.at);
    FeedLine line;
    line.at = said.at;
    line.kind = "say";
    line.by = said.by;
    line.text = said.text;
    std::error_code ec;
    if (!said.audio.empty() && std::filesystem::is_regular_file(said.audio, ec)) {
      Take take;
      take.id = said.id;
      take.kind = said.mix ? Take::Kind::Mix : Take::Kind::Part;
      take.handed = true;
      take.what = said.part;
      take.by = said.by;
      take.at = said.at;
      take.file = said.audio;
      if (!said.mix) take.source = said.source;
      line.take = take.id;
      auto& all = take.kind == Take::Kind::Mix ? song.mixes : song.parts;
      if (!said.mix)
        all.erase(std::remove_if(all.begin(), all.end(), [&](const Take& older) { return older.what == take.what; }), all.end());
      all.push_back(std::move(take));
    }
    if (line.text.empty()) {
      if (said.mix)
        line.text = say("Mix ready", "Mixagem pronta");
      else if (!said.part.empty())
        line.text = said.part + say(": ready", ": parte pronta");
    }
    if (!said.text.empty() || !said.next.empty() || said.step > 0) {
      // A step, or what comes next, without a sentence: the thought is still the one before.
      const bool thought = !said.text.empty();
      if (thought) song.saidText = said.text;
      if (thought || !said.next.empty() || said.step != song.step) song.saidNext = said.next;
      if (thought || song.saidText.empty()) song.saidAt = said.at;
      if (thought || said.step > 0) {
        song.step = said.step;
        song.of = said.of;
      }
    }
    if (!line.text.empty()) song.feed.push_back(std::move(line));
  }
}

bool LiveReader::changed() {
  if (folderTimes() != folders_ || (lookAgainAt_ != 0 && nowMs() >= lookAgainAt_)) return true;
  return someRunning_ && nowMs() - readAt_ >= kLookAnywayMs;
}

View LiveReader::read() {
  folders_ = folderTimes();
  readAt_ = nowMs();
  // Another change within the same tick of the file system's clock would not show in them.
  const auto clock = std::filesystem::file_time_type::clock::now();
  const bool settled = std::none_of(folders_.begin(), folders_.end(), [&](const auto& time) { return clock - time < kClockTick; });
  for (auto& entry : hosts_) entry.second.used = false;
  for (auto& entry : texts_) entry.second.used = false;
  View view;
  readHosts(view);
  readTakes(view);
  bool complete = true;
  std::vector<Message> told = messages({}, &complete);
  lookAgainAt_ = !settled ? readAt_ + kSettledMs : complete ? 0 : readAt_ + kUnreadableAgainMs;
  for (Message& message : told) {
    if (message.keys.empty()) continue;
    std::vector<FeedLine> lines(1);
    lines[0].at = message.at;
    lines[0].kind = "message";
    lines[0].by = message.by;
    lines[0].human = message.byKind == "human";
    lines[0].text = message.text;
    lines[0].message = message.id;
    for (const Message::Reply& reply : message.replies) {
      FeedLine& line = lines.emplace_back(lines[0]);
      line.at = reply.at;
      line.kind = "reply";
      line.by = reply.by;
      line.human = false;
      line.text = reply.text;
    }
    if (view.find(message.keys) == nullptr) songOf(view, message.keys, message.title);
    // It does not make one song of two that it was sent to: they can have been shown as one then.
    for (Song& song : view.songs) {
      if (!share(song.keys, message.keys)) continue;
      song.feed.insert(song.feed.end(), lines.begin(), lines.end());
      song.messages.push_back(message);
    }
  }
  for (Song& song : view.songs) {
    for (auto* all : {&song.mixes, &song.recordings}) {
      newestFirst(*all);
      // Agents write take after take to one file, and delete it.
      std::size_t foreign = 0;
      std::set<std::string> seen;
      std::erase_if(*all, [&](const Take& take) {
        if (take.ours) return false;
        return ++foreign > kMaxForeignTakes || !seen.insert(take.id).second || std::abs(modifiedMs(take.file) - take.at) > kSameTakeMs;
      });
    }
    std::stable_sort(song.parts.begin(), song.parts.end(), [](const Take& a, const Take& b) { return a.at < b.at; });
    std::stable_sort(song.hosts.begin(), song.hosts.end(), [](const HostSeen& a, const HostSeen& b) {
      return a.running != b.running ? a.running : a.lastWork > b.lastWork;
    });
    std::stable_sort(song.doing.begin(), song.doing.end(), [](const Doing& a, const Doing& b) { return a.since > b.since; });
    std::stable_sort(song.feed.begin(), song.feed.end(), [](const FeedLine& a, const FeedLine& b) { return a.at < b.at; });
    std::stable_sort(song.messages.begin(), song.messages.end(), [](const Message& a, const Message& b) { return a.at < b.at; });
    if (song.feed.size() > kMaxFeed) song.feed.erase(song.feed.begin(), song.feed.end() - static_cast<std::ptrdiff_t>(kMaxFeed));
    // A recording can be heard from the line that tells of it: the one nearest in time of those
    // about the same file, which take after take is written to.
    for (const auto* all : {&song.mixes, &song.recordings})
      for (const Take& take : *all) {
        FeedLine* nearest = nullptr;
        for (FeedLine& line : song.feed)
          if (!take.source.empty() && line.file == take.source && line.take.empty() && std::abs(line.at - take.at) < kSameTakeMs &&
              (nearest == nullptr || std::abs(line.at - take.at) < std::abs(nearest->at - take.at)))
            nearest = &line;
        if (nearest != nullptr) nearest->take = take.id;
      }
  }
  std::stable_sort(view.songs.begin(), view.songs.end(), [](const Song& a, const Song& b) { return a.lastWork > b.lastWork; });
  std::erase_if(hosts_, [](const auto& entry) { return !entry.second.used; });
  std::erase_if(texts_, [](const auto& entry) { return !entry.second.used; });
  return view;
}

std::shared_ptr<const Project> LiveReader::project(long long pid) {
  const std::filesystem::path file = directory() / "projects" / (std::to_string(pid) + ".json");
  std::error_code ec;
  const auto time = std::filesystem::last_write_time(file, ec);
  if (ec) return nullptr;
  CachedProject& cached = projects_[pid];
  if (cached.project != nullptr && cached.time == time) return cached.project;
  try {
    const json content = readObject(file);
    if (!content.contains("project")) return cached.project;
    cached.project = std::make_shared<const Project>(projectFromJson(content["project"]));
    cached.time = time;
  } catch (const std::exception&) {
    // One of a newer MaxDaw: the last one that could be read stays.
  }
  return cached.project;
}

// --- live.status -------------------------------------------------------------------------

json viewJson(const View& view) {
  json songs = json::array();
  for (const Song& song : view.songs) {
    json row = {{"song", song.title}, {"running", song.running()}, {"lastWork", song.lastWork}};
    json doing = json::array();
    for (const Doing& one : song.doing) {
      json entry = {{"text", one.what.empty() ? one.text : one.text + " " + one.what}, {"by", one.by}};
      if (one.fraction >= 0) entry["fraction"] = std::round(one.fraction * 1000) / 1000;
      doing.push_back(std::move(entry));
    }
    if (!doing.empty()) row["doing"] = std::move(doing);
    if (!song.saidText.empty() || !song.saidNext.empty() || song.step > 0) {
      row["said"] = {{"text", song.saidText}, {"at", song.saidAt}};
      if (!song.saidNext.empty()) row["said"]["next"] = song.saidNext;
      if (song.step > 0) row["said"]["step"] = song.step;
      if (song.of > 0) row["said"]["of"] = song.of;
    }
    json parts = json::array();
    for (const Take& part : song.parts) parts.push_back(part.what);
    if (!parts.empty()) row["parts"] = std::move(parts);
    if (!song.mixes.empty()) row["mixAt"] = song.mixes.front().at;
    std::size_t waiting = 0;
    for (const Message& message : song.messages) waiting += message.read == 0 && !message.isSettled() ? 1 : 0;
    if (waiting > 0) row["unreadMessages"] = waiting;
    songs.push_back(std::move(row));
  }
  return {{"window", viewerRuns()}, {"songs", std::move(songs)}, {"text", viewText(view)}};
}

std::string viewText(const View& view) {
  std::string out;
  for (const Song& song : view.songs) {
    out += song.title + ": ";
    std::vector<std::string> now;
    for (const Doing& one : song.doing)
      now.push_back((one.what.empty() ? one.text : one.text + " " + one.what) +
                    (one.fraction >= 0 ? " " + std::to_string(static_cast<int>(one.fraction * 100)) + "%" : std::string()));
    if (now.empty()) now.push_back(song.running() ? say("the agent is thinking", "o agente está pensando") : say("nothing is running", "nada em andamento"));
    out += text::join(now, "; ");
    if (song.step > 0) out += say("; step ", "; etapa ") + std::to_string(song.step) + (song.of > 0 ? "/" + std::to_string(song.of) : std::string());
    if (!song.saidText.empty()) out += "; \"" + song.saidText + "\"";
    if (!song.saidNext.empty()) out += say("; then \"", "; depois \"") + song.saidNext + "\"";
    if (!song.parts.empty()) out += "; " + std::to_string(song.parts.size()) + (song.parts.size() == 1 ? say(" part", " parte") : say(" parts", " partes"));
    out += "\n";
  }
  return out.empty() ? say("No agent has worked in the last days.\n", "Nenhum agente trabalhou nos últimos dias.\n") : out;
}

}  // namespace maxdaw::live
