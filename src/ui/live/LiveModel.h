#pragma once

#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <juce_events/juce_events.h>

#include "core/live/LiveView.h"
#include "ui/live/TrackSound.h"

namespace maxdaw::ui {

// What the live window shows, read from the live folder by a thread of its own: it can hold
// hundreds of files, and a drive can be slow.
class LiveModel final : private juce::AsyncUpdater {
 public:
  using Projects = std::map<long long, std::shared_ptr<const Project>>;  // by pid
  struct Snapshot {
    live::View view;
    std::vector<std::string> followed;  // the keys of the song that was followed then
    Projects projects;                  // of that song: one for each of its parts
    // What there is to hear in the projects themselves: the tracks made of audio, by their id.
    std::map<long long, std::map<std::string, std::shared_ptr<const TrackSound>>> sounds;
  };

  LiveModel();
  ~LiveModel() override;

  // Message thread. Never nullptr; replaced as a whole.
  std::shared_ptr<const Snapshot> snapshot() const { return shown_; }
  // The song whose projects are read. Empty: the one worked on last.
  void follow(std::vector<std::string> keys);
  // Look now, not at the next tick: something was written.
  void refresh();

  std::function<void()> onChange;                 // message thread
  std::function<void(json request)> onRequest;    // what other programs ask of the window

 private:
  void handleAsyncUpdate() override;
  void loop();

  std::shared_ptr<const Snapshot> shown_ = std::make_shared<Snapshot>();
  std::mutex mutex_;
  std::condition_variable wake_;
  bool ending_ = false;
  bool now_ = false;
  std::vector<std::string> followed_;
  std::shared_ptr<const Snapshot> read_;
  std::vector<json> requests_;
  std::thread thread_;
};

// The hosts whose projects make up the picture of a song: of each part the one that worked on
// it last, of those in `projects`. In the order in which the parts came up, so that they keep
// their places while the hosts take turns.
std::vector<const live::HostSeen*> hostsToShow(const live::Song& song, const LiveModel::Projects& projects);
// What a host is about: its part, else its project's folder, else its name.
std::string partOf(const live::HostSeen& host);

}  // namespace maxdaw::ui
