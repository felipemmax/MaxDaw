#include "ui/util/CommandRunner.h"

#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr std::size_t kMaxLogEntries = 500;

juce::String errorText(const CommandError& error) {
  juce::String text = toJuce(error.code) + ": " + toJuce(error.what());
  if (!error.hint.empty()) text += "  (" + toJuce(error.hint) + ")";
  return text;
}

juce::String shortValue(const json& value) {
  if (value.is_string()) return toJuce(value.get<std::string>());
  juce::String text = toJuce(value.dump());
  if (text.length() > 40) text = text.substring(0, 37) + "...";
  return text;
}

}  // namespace

juce::String describeCommand(std::string_view name, const json& params) {
  juce::String text = toJuce(std::string(name));
  if (!params.is_object()) return text;
  int shown = 0;
  for (auto it = params.begin(); it != params.end(); ++it) {
    if (it.key() == "gesture") continue;
    if (++shown > 5) {
      text += " ...";
      break;
    }
    text += " " + toJuce(it.key()) + "=" + shortValue(it.value());
  }
  return text;
}

json arrayIn(const json& result, std::initializer_list<const char*> keys) {
  if (result.is_array()) return result;
  if (!result.is_object()) return json::array();
  for (const char* key : keys)
    if (const auto it = result.find(key); it != result.end() && it->is_array()) return *it;
  for (auto it = result.begin(); it != result.end(); ++it)
    if (it->is_array()) return *it;
  return json::array();
}

juce::String textOf(const json& object, const char* key, const juce::String& fallback) {
  if (!object.is_object()) return fallback;
  const auto it = object.find(key);
  if (it == object.end() || it->is_null()) return fallback;
  if (it->is_string()) return toJuce(it->get<std::string>());
  if (it->is_number() || it->is_boolean()) return toJuce(it->dump());
  return fallback;
}

double numberOf(const json& object, const char* key, double fallback) {
  if (!object.is_object()) return fallback;
  const auto it = object.find(key);
  return it != object.end() && it->is_number() ? it->get<double>() : fallback;
}

bool boolOf(const json& object, const char* key, bool fallback) {
  if (!object.is_object()) return fallback;
  const auto it = object.find(key);
  return it != object.end() && it->is_boolean() ? it->get<bool>() : fallback;
}

CommandRunner::CommandRunner(const UiContext& context) : context_(context) {}

CommandRunner::~CommandRunner() {
  alive_->store(false);
  // The host shuts its dispatcher down before destroying the window, so a worker
  // waiting for the message thread gives up instead of deadlocking this join.
  for (auto& worker : workers_)
    if (worker.joinable()) worker.join();
}

bool CommandRunner::has(std::string_view name) const { return context_.registry.find(name) != nullptr; }

std::string CommandRunner::newGesture() { return "ui-" + std::to_string(++gestureCounter_); }

std::optional<json> CommandRunner::run(std::string_view name, json params) {
  return execute(name, std::move(params), false);
}

std::optional<json> CommandRunner::query(std::string_view name, json params) {
  return execute(name, std::move(params), true);
}

std::optional<json> CommandRunner::run(std::string_view name, json params, juce::String& failure) {
  failure.clear();
  return execute(name, std::move(params), false, &failure);
}

std::optional<json> CommandRunner::runBatch(json commands, const juce::String& what) {
  juce::String failure;
  return runBatch(std::move(commands), what, failure);
}

std::optional<json> CommandRunner::runBatch(json commands, const juce::String& what, juce::String& failure) {
  failure.clear();
  if (!commands.is_array() || commands.empty()) return json::array();
  if (commands.size() == 1) {
    auto result = run(commands[0].value("cmd", std::string()), commands[0].value("params", json::object()), failure);
    if (!result) return std::nullopt;
    return json::array({*result});
  }
  const std::size_t count = commands.size();
  auto result = execute("batch", json{{"commands", std::move(commands)}, {"atomic", true}}, true, &failure);
  if (result) report(what + " (" + juce::String(static_cast<int>(count)) + " commands)");
  return result;
}

std::optional<json> CommandRunner::execute(std::string_view name, json params, bool quiet, juce::String* failureOut) {
  const juce::String description = quiet ? juce::String() : describeCommand(name, params);
  ++depth_;
  std::optional<json> result;
  juce::String failure;
  try {
    result = context_.registry.run(context_.commands, name, params);
  } catch (const CommandError& error) {
    failure = errorText(error);
  } catch (const std::exception& error) {
    failure = juce::String("E_INTERNAL: ") + juce::String::fromUTF8(error.what());
  }
  --depth_;
  if (failureOut != nullptr) *failureOut = failure;
  if (failure.isNotEmpty()) {
    // A batch is run "quiet" only to control its success text; its failure is news.
    if (!quiet || name == "batch") report(toJuce(std::string(name)) + " failed - " + failure, true);
    return std::nullopt;
  }
  if (!quiet) report(description);
  return result;
}

void CommandRunner::runAsync(std::string name, json params, AsyncDone done, AsyncProgress progress) {
  report(describeCommand(name, params) + " ...");
  ++activeWorkers_;
  auto alive = alive_;
  const CommandRegistry* registry = &context_.registry;
  CommandContext commands(context_.commands);
  if (progress)
    commands.setProgressSink([alive, progress = std::move(progress)](double fraction, const std::string& message) {
      // Posted in order, so every report arrives before `done` (posted last).
      juce::MessageManager::callAsync([alive, progress, fraction, message = toJuce(message)]() {
        if (alive->load()) progress(fraction, message);
      });
    });
  workers_.emplace_back([this, alive, registry, commands = std::move(commands), name = std::move(name),
                         params = std::move(params), done = std::move(done)]() mutable {
    std::optional<json> result;
    juce::String failure;
    try {
      result = registry->run(commands, name, params);
    } catch (const CommandError& error) {
      failure = errorText(error);
    } catch (const std::exception& error) {
      failure = juce::String("E_INTERNAL: ") + juce::String::fromUTF8(error.what());
    }
    juce::MessageManager::callAsync([this, alive, name, result = std::move(result), failure, done = std::move(done)]() {
      if (!alive->load()) return;
      --activeWorkers_;
      if (failure.isNotEmpty())
        report(toJuce(name) + " failed - " + failure, true);
      else
        report(toJuce(name) + " finished");
      if (done) done(result, failure);
    });
  });
}

void CommandRunner::report(const juce::String& text, bool error, bool agent) {
  LogEntry entry{juce::Time::getCurrentTime(), text, error, agent};
  log_.push_back(entry);
  while (log_.size() > kMaxLogEntries) log_.pop_front();
  listeners_.call([&](Listener& listener) { listener.commandReported(entry); });
}

}  // namespace maxdaw::ui
