#pragma once

#include <atomic>
#include <deque>
#include <functional>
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
  // Progress of a worker command (CommandContext::progress): fraction 0..1 and what
  // it is doing, on the message thread.
  using AsyncProgress = std::function<void(double fraction, const juce::String& message)>;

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
  // thread afterwards (not at all when the runner is destroyed first). `progress`,
  // when given, gets the command's progress reports on the message thread, all of
  // them before `done`.
  void runAsync(std::string name, json params, AsyncDone done, AsyncProgress progress = {});

  bool has(std::string_view name) const;
  // True while a GUI-initiated command is executing.
  bool isRunning() const { return depth_ > 0; }
  // True while a worker command started by runAsync has not reported back yet.
  bool hasActiveWorker() const { return activeWorkers_ > 0; }
  // A fresh undo-coalescing key: pass it as "gesture" to every command of one drag.
  std::string newGesture();

  void report(const juce::String& text, bool error = false, bool agent = false);
  const std::deque<LogEntry>& log() const { return log_; }

  void addListener(Listener* listener) { listeners_.add(listener); }
  void removeListener(Listener* listener) { listeners_.remove(listener); }

 private:
  std::optional<json> execute(std::string_view name, json params, bool quiet, juce::String* failureOut = nullptr);

  UiContext context_;
  int depth_ = 0;
  int activeWorkers_ = 0;
  unsigned long long gestureCounter_ = 0;
  std::deque<LogEntry> log_;
  juce::ListenerList<Listener> listeners_;
  std::vector<std::thread> workers_;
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
