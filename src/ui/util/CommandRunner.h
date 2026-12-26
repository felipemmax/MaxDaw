#pragma once

#include <atomic>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/MainWindow.h"

namespace maxdaw::ui {

// The GUI's one way of running commands. It never throws: a failing command (also
// one that is not registered in this build) is reported to the status bar and the
// log, and the caller gets nullopt.
//
// It also knows whether a project change came from the GUI: a Session change that
// arrives while no GUI command is running was made by an agent (CLI / MCP).
class CommandRunner {
 public:
  struct LogEntry {
    juce::Time time;
    juce::String text;
    bool error = false;
    bool agent = false;
  };

  struct Listener {
    virtual ~Listener() = default;
    virtual void commandReported(const LogEntry& entry) = 0;
  };

  using AsyncDone = std::function<void(std::optional<json> result, juce::String error)>;

  explicit CommandRunner(const UiContext& context);
  ~CommandRunner();
  CommandRunner(const CommandRunner&) = delete;
  CommandRunner& operator=(const CommandRunner&) = delete;

  // Runs a command on the message thread and reports the outcome.
  std::optional<json> run(std::string_view name, json params = json::object());
  // Same, but silent: for queries and polls whose failure is not news.
  std::optional<json> query(std::string_view name, json params = json::object());
  // [{"cmd", "params"}...] as one atomic undo step. An empty list does nothing.
  std::optional<json> runBatch(json commands, const juce::String& what);
  // run() and runBatch() that also hand back what went wrong ("E_CODE: message
  // (hint)"; empty on success), for a component that shows the error in place too.
  std::optional<json> run(std::string_view name, json params, juce::String& failure);
  std::optional<json> runBatch(json commands, const juce::String& what, juce::String& failure);
  // Worker commands (render, plugin.scan, analyze) must not block the message
  // thread: this runs one on a background thread and calls `done` on the message
  // thread afterwards (not at all when the runner is destroyed first).
  void runAsync(std::string name, json params, AsyncDone done);
  // Same, but silent, as query() is to run().
  void queryAsync(std::string name, json params, AsyncDone done);

  // A worker command that runAsync started and that has not reported back yet: how far it
  // is (CommandContext::progress). It goes on when the dialog that started it is closed, so
  // the dialogs ask here instead of remembering.
  struct Work {
    double fraction = 0.0;
    juce::String message;
  };
  std::optional<Work> work(std::string_view name) const;

  // Whether the `failure` a command ended with says that somebody stopped it.
  static bool isCancelled(const juce::String& failure);
  // Whether it was refused because an audio export runs (CommandSpec::lockedByExport).
  static bool isExportLock(const juce::String& failure);
  // Whether the command does it all the same when this parameter is true: its hint says so.
  static bool isOverruledBy(const juce::String& failure, const char* param);
  // `failure` for a human: without its code, the hint on a line of its own and not telling
  // to run the command again but to try again. An export in the way is said without
  // naming commands, and the media folder by its place in the menu.
  static juce::String plainFailure(const juce::String& failure);

  // Called when a command of the window's was refused because of an export.
  std::function<void()> onExportLock;

  bool has(std::string_view name) const;
  // True while a GUI-initiated command is executing.
  bool isRunning() const { return depth_ > 0; }
  // True while a worker command started by runAsync has not reported back yet.
  bool hasActiveWorker() const;
  // A fresh undo-coalescing key: pass it as "gesture" to every command of one drag.
  std::string newGesture();

  void report(const juce::String& text, bool error = false, bool agent = false);
  const std::deque<LogEntry>& log() const { return log_; }

  void addListener(Listener* listener) { listeners_.add(listener); }
  void removeListener(Listener* listener) { listeners_.remove(listener); }

 private:
  // Written by the thread of the command, read by the message thread.
  struct Progress {
    std::mutex mutex;
    double fraction = 0.0;
    std::string message;
  };
  struct Worker {
    int id = 0;
    std::string name;
    bool quiet = false;
    std::shared_ptr<Progress> progress = std::make_shared<Progress>();
    std::thread thread;
  };

  void start(std::string name, json params, AsyncDone done, bool quiet);
  void finish(int id, std::optional<json> result, const juce::String& failure, const AsyncDone& done);
  std::optional<json> execute(std::string_view name, json params, bool quiet, juce::String* failureOut = nullptr);

  UiContext context_;
  int depth_ = 0;
  unsigned long long gestureCounter_ = 0;
  std::deque<LogEntry> log_;
  juce::ListenerList<Listener> listeners_;
  std::list<Worker> workers_;  // message thread only
  int lastWorkerId_ = 0;
  std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
};

// "track.set id=t1 volumeDb=-6" — short enough for a status bar.
juce::String describeCommand(std::string_view name, const json& params);
// The array inside a list result, whatever the command chose to call it: the result
// itself when it is an array, otherwise the member named by one of `keys`, otherwise
// the first array member.
json arrayIn(const json& result, std::initializer_list<const char*> keys = {});
// Member access that never throws on a missing key or a wrong type.
juce::String textOf(const json& object, const char* key, const juce::String& fallback = {});
double numberOf(const json& object, const char* key, double fallback = 0.0);
bool boolOf(const json& object, const char* key, bool fallback = false);

}  // namespace maxdaw::ui
