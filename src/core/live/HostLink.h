#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <juce_events/juce_events.h>

#include "core/commands/CommandRegistry.h"
#include "core/live/ActivityLog.h"
#include "core/live/LiveFolder.h"
#include "core/live/Messages.h"
#include "core/live/RecordingWriter.h"
#include "core/rpc/RpcServer.h"
#include "core/session/Session.h"

namespace maxdaw::live {

// A host's side of MaxDaw Live (docs/ARCHITECTURE.md section 12): tells the window what the
// agents do in it, and the agents what the human says there. Nothing of it waits for the
// message thread, which a loading plugin can hold for half a minute, and nothing of it can fail
// a command: what cannot be written is written the next time.
//
// Created and destroyed on the message thread; run() is called on RPC threads.
class HostLink final : private Session::Listener {
 public:
  struct Hooks {
    // Message thread.
    std::function<CallerInfo()> editor;    // who makes the change that listeners are being told of
    std::function<bool()> windowVisible;   // this host's own window
    std::function<bool()> hasSound;        // it may open an audio device
  };

  // `renderer` may be nullptr. Without live::enabled() it does nothing but pass commands on.
  HostLink(Session& session, const CommandRegistry& registry, RenderService* renderer, std::string instance, Hooks hooks);
  ~HostLink() override;
  HostLink(const HostLink&) = delete;
  HostLink& operator=(const HostLink&) = delete;

  // Runs a command that came over RPC. Throws what it throws, and E_STATE without running it
  // when the human has told the agents to stop and this one has not read it.
  json run(const std::string& method, const json& params, const RpcServer::Handler& handler);

  // Before the RPC server stops: the host's last words are written. Nothing is told after it.
  void shutDown();

  const ActivityLog& log() const { return log_; }

 private:
  void projectChanged(const ChangeSet& changes, const Project& before) override;
  void look();  // message thread, twice a second
  void loop();
  void publish(bool ended);
  void readMessages();  // when there may be new ones; any thread
  void agentWorks();
  bool isWork(const std::string& method) const;
  // What the result of a command says, in the log.
  void logResult(const std::string& method, const json& params, const json& result, const CallerInfo& caller);
  // `cancelled`: it had begun, an export that has just been cancelled.
  void requireNoStop(const std::string& agent, bool cancelled = false);
  void cancelWhatIsStopped();
  // `method` and `result`: of the command that the agent gets the answer to.
  void tellAgent(const CallerInfo& caller, const std::string& method = {}, const json& result = {});
  void adoptEarlierWords();
  void openWindowIfWanted();

  // One that works here. Agents have no more than a name, which several can share: a script
  // that records with four hosts at a time is one name in all of them.
  struct Agent {
    std::int64_t began = 0;  // to work on this song: remember()
    std::int64_t from = 0;   // its present stretch of work, short breaks included
    std::int64_t to = 0;
    std::int64_t toldAt = 0;
    std::set<std::string> told;     // ids of messages
    std::set<std::string> refused;  // those for which work was refused it before it had read them
    std::set<std::string> missed;   // those read under its name in another host while it worked here
    std::multiset<std::int64_t> exportsSince;  // when it asked for those that run or wait here
    std::optional<Message> cancelledFor;       // why its export is being cancelled
  };
  void remember(const std::string& name);
  // With mutex_ held, all of these.
  bool isAwaitedAs(const std::string& key, const std::vector<std::string>& others) const;
  void worksNow(const std::string& name);
  std::vector<Message> newsFor(const std::string& name) const;
  std::optional<Message> stopFor(const std::string& name) const;
  // One that was said after the agent asked for the export it is making. It may have read it
  // since, beside the export: that goes on all the same.
  std::optional<Message> stopForExport(const std::string& name) const;
  std::string projectMark() const;               // Message::project of what is open here
  bool isOfThisProject(const Message& message) const;  // a comment
  // The agent has it from the result of the command itself.
  bool isShown(const Message& message, const Agent& agent, const std::string& method, const json& result) const;
  // Without. `rendering`: its work goes on at this moment.
  void findMissed(const std::string& name, bool rendering = false);
  // Another host of this song has been at work in the last minutes.
  bool othersWork();
  static bool someoneElseWorksOn(const std::vector<std::string>& keys);

  Session& session_;
  const CommandRegistry& registry_;
  RenderService* renderer_;
  const Hooks hooks_;
  const Identity named_;
  ActivityLog log_;
  RecordingWriter recordings_;

  std::atomic<bool> working_{false};     // an agent has worked here
  std::atomic<std::int64_t> wanted_{0};  // since when the window should be up; 0 = not
  std::atomic<bool> renamed_{false};     // the project has got a folder, and with it another name

  // What the message thread last saw, for the others.
  struct Seen {
    std::shared_ptr<const Project> project;
    std::uint64_t revision = 0;  // ActivityLog::revision of it
    std::filesystem::path directory;
    std::filesystem::path media;  // where its clips' files are; empty: it has none yet
    std::filesystem::path mediaRoot;
    int number = 0;  // Session::projectNumber
    bool window = false;
    bool sound = false;
  };
  std::mutex mutex_;
  Seen seen_;
  Identity identity_;
  std::int64_t mediaLookedAt_ = 0;  // message thread
  int savedAs_ = 0;           // how often a project has gone on in another folder
  std::vector<json> before_;  // the projects that agents have worked on here before this one
  std::vector<Message> messages_;     // about this song
  std::int64_t messagesVersion_ = 0;  // that messages_ is, and whose
  std::vector<std::string> messagesKeys_;
  std::map<std::string, Agent> agents_;
  std::set<std::string> remembered_;  // those of them that were looked up
  bool othersWork_ = false;
  std::int64_t othersLookedAt_ = 0;
  std::condition_variable wake_;
  bool ending_ = false;
  bool soon_ = false;  // the window should know at once
  std::mutex reading_;  // one looks at the messages at a time; taken before mutex_

  // Of the publishing thread.
  std::string published_;
  std::uint64_t publishedRevision_ = 0;
  std::uint64_t cancelledExport_ = 0;
  std::int64_t projectWrittenAt_ = 0;
  std::int64_t adoptUntil_ = 0;
  std::int64_t adoptedAt_ = 0;
  bool cleaned_ = false;

  bool shutDown_ = false;
  juce::TimedCallback timer_{[this] { look(); }};
  std::thread thread_;
};

}  // namespace maxdaw::live
