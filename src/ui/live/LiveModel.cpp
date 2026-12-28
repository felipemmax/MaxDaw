#include "ui/live/LiveModel.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <utility>

#include "core/util/Files.h"

namespace maxdaw::ui {

namespace {
constexpr auto kTick = std::chrono::milliseconds(200);
constexpr auto kCleanEvery = std::chrono::minutes(30);
constexpr std::size_t kMostParts = 48;
constexpr int kLookBack = 4;

bool hasMusic(const Project& project) {
  return std::any_of(project.tracks.begin(), project.tracks.end(), [](const Track& track) { return !track.clips.empty(); });
}

// Of each part the newest project, unless that has nothing in it yet: a host that has just
// begun with a part does not make what is known of it disappear.
LiveModel::Projects projectsOf(const live::Song& song, live::LiveReader& reader) {
  struct Pick {
    int looked = 0;
    long long pid = 0;
    std::shared_ptr<const Project> project;
    bool music = false;
  };
  std::map<std::string, Pick> picks;
  for (const live::HostSeen& host : song.hosts) {
    const std::string part = partOf(host);
    if (picks.size() >= kMostParts && picks.count(part) == 0) continue;
    Pick& pick = picks[part];
    if (pick.music || pick.looked >= kLookBack) continue;
    ++pick.looked;
    auto project = reader.project(host.pid);
    if (project == nullptr) continue;
    const bool music = hasMusic(*project);
    if (pick.project != nullptr && !music) continue;
    pick = {pick.looked, host.pid, std::move(project), music};
  }
  LiveModel::Projects out;
  for (auto& [part, pick] : picks)
    if (pick.project != nullptr) out[pick.pid] = std::move(pick.project);
  return out;
}
}  // namespace

std::string partOf(const live::HostSeen& host) {
  // A project with a folder is one project, however many hosts have had it open.
  return !host.part.empty() ? host.part : !host.directory.empty() ? files::toUtf8(host.directory) : host.instance;
}

std::vector<const live::HostSeen*> hostsToShow(const live::Song& song, const LiveModel::Projects& projects) {
  std::map<std::string, std::int64_t> since;
  for (const live::HostSeen& host : song.hosts) {
    const auto [it, first] = since.try_emplace(partOf(host), host.startedAt);
    if (!first) it->second = std::min(it->second, host.startedAt);
  }
  std::vector<const live::HostSeen*> out;
  std::set<std::string> parts;
  // Song::hosts has the running ones first, then the newest.
  for (const live::HostSeen& host : song.hosts)
    if (projects.count(host.pid) != 0 && parts.insert(partOf(host)).second) out.push_back(&host);
  std::reverse(out.begin(), out.end());
  std::stable_sort(out.begin(), out.end(), [&](const live::HostSeen* a, const live::HostSeen* b) { return since[partOf(*a)] < since[partOf(*b)]; });
  return out;
}

LiveModel::LiveModel() {
  thread_ = std::thread([this] { loop(); });
}

LiveModel::~LiveModel() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    ending_ = true;
  }
  wake_.notify_all();
  thread_.join();
  cancelPendingUpdate();
}

void LiveModel::follow(std::vector<std::string> keys) {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (keys == followed_) return;
    followed_ = std::move(keys);
    now_ = true;
  }
  wake_.notify_all();
}

void LiveModel::refresh() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    now_ = true;
  }
  wake_.notify_all();
}

void LiveModel::handleAsyncUpdate() {
  std::vector<json> requests;
  bool changed = false;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (read_ != nullptr) {
      shown_ = std::exchange(read_, nullptr);
      changed = true;
    }
    requests = std::exchange(requests_, {});
  }
  if (changed && onChange) onChange();
  if (onRequest)
    for (json& request : requests) onRequest(std::move(request));
}

void LiveModel::loop() {
  live::LiveReader reader;
  // By what they were found with: looking for their files takes a moment.
  struct Sounds {
    std::shared_ptr<const Project> project;
    std::filesystem::path directory;
    std::filesystem::path media;
    std::map<std::string, std::shared_ptr<const TrackSound>> tracks;
  };
  std::map<long long, Sounds> sounds;
  std::vector<std::string> followed;
  auto cleanAt = std::chrono::steady_clock::now();
  bool first = true;
  for (;;) {
    bool now = first;
    first = false;
    {
      std::unique_lock<std::mutex> lock(mutex_);
      if (!now) wake_.wait_for(lock, kTick, [this] { return ending_ || now_; });
      if (ending_) return;
      now = std::exchange(now_, false) || now;
      followed = followed_;
    }
    try {
      std::vector<json> requests = live::takeRequests();
      std::shared_ptr<Snapshot> next;
      if (now || reader.changed()) {
        next = std::make_shared<Snapshot>();
        next->view = reader.read();
        const live::Song* song = next->view.find(followed);
        if (song == nullptr && !next->view.songs.empty()) song = &next->view.songs.front();
        if (song != nullptr) {
          next->followed = song->keys;
          next->projects = projectsOf(*song, reader);
          std::erase_if(sounds, [&](const auto& entry) { return next->projects.count(entry.first) == 0; });
          for (const live::HostSeen& host : song->hosts) {
            const auto project = next->projects.find(host.pid);
            if (project == next->projects.end()) continue;
            auto& known = sounds[host.pid];
            if (known.project != project->second || known.directory != host.directory || known.media != host.media) {
              known = {project->second, host.directory, host.media, {}};
              for (const Track& track : project->second->tracks)
                if (auto sound = TrackSound::of(*project->second, track, host)) known.tracks[track.id] = std::move(sound);
            }
            if (!known.tracks.empty()) next->sounds[host.pid] = known.tracks;
          }
        }
      }
      if (next != nullptr || !requests.empty()) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (next != nullptr) read_ = std::move(next);
        for (json& request : requests) requests_.push_back(std::move(request));
        triggerAsyncUpdate();
      }
      if (std::chrono::steady_clock::now() >= cleanAt) {
        cleanAt = std::chrono::steady_clock::now() + kCleanEvery;
        live::clean();
      }
    } catch (const std::exception&) {
      // Looked at again in a moment.
    }
  }
}

}  // namespace maxdaw::ui
