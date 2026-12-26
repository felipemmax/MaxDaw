#include "core/commands/CommandRegistry.h"

#include <algorithm>
#include <optional>
#include <stdexcept>

#include "core/commands/Schema.h"
#include "core/util/Text.h"

namespace maxdaw {

namespace {

constexpr std::size_t kMaxSummaryLength = 80;

// "track.add": dot-separated segments, each lowerCamel alphanumeric.
bool isValidCommandName(std::string_view name) {
  if (name.empty()) return false;
  bool segmentStart = true;
  for (const char c : name) {
    if (c == '.') {
      if (segmentStart) return false;
      segmentStart = true;
      continue;
    }
    const bool lower = c >= 'a' && c <= 'z';
    const bool other = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    if (segmentStart ? !lower : !(lower || other)) return false;
    segmentStart = false;
  }
  return !segmentStart;
}

bool isRequiredParam(const json& params, const std::string& name) {
  const auto required = params.find("required");
  if (required == params.end() || !required->is_array()) return false;
  return std::find(required->begin(), required->end(), json(name)) != required->end();
}

// The main object of a command answers to both names agents guess for it: its id
// param (`id`) and the kind of thing it names (`track`, `clip`, `slot`, ...), so
// track.set --track t1, marker.set --id m2 and fx.set --id p4 all work. Within a
// group the two spellings then mean the same everywhere (track.set takes id,
// track.setInstrument takes track).
void addGroupAliases(CommandSpec& spec) {
  static const std::vector<std::string> kinds = {"track", "clip", "comment", "marker", "send", "slot"};
  const std::string group = spec.name.substr(0, spec.name.find('.'));
  // plugin.* and fx.* name a plugin slot.
  const std::string kind = group == "plugin" || group == "fx" ? "slot" : group;
  if (std::find(kinds.begin(), kinds.end(), kind) == kinds.end()) return;
  const auto names = schema::propertyNames(spec.params);
  const auto has = [&](const std::string& name) { return std::find(names.begin(), names.end(), name) != names.end(); };
  if (has("id") && !has(kind) && isRequiredParam(spec.params, "id")) schema::addAlias(spec.params, kind, "id");
  if (!has("id") && has(kind) && isRequiredParam(spec.params, kind)) schema::addAlias(spec.params, "id", kind);
}

}  // namespace

ordered_json specToJson(const CommandSpec& spec) {
  ordered_json j;
  j["name"] = spec.name;
  j["summary"] = spec.summary;
  if (!spec.details.empty()) j["details"] = spec.details;
  j["mutates"] = spec.mutates;
  if (spec.thread == CommandThread::Worker) j["thread"] = "worker";
  if (!spec.allowInBatch || spec.thread == CommandThread::Worker) j["batch"] = false;
  j["params"] = ordered_json(spec.params);
  if (!spec.examples.empty()) j["examples"] = spec.examples;
  return j;
}

void CommandRegistry::add(CommandSpec spec, CommandFn fn) {
  if (!isValidCommandName(spec.name))
    throw std::logic_error("CommandRegistry: invalid command name '" + spec.name + "'");
  if (spec.summary.empty() || spec.summary.size() > kMaxSummaryLength)
    throw std::logic_error("CommandRegistry: " + spec.name + " needs a summary of 1.." +
                           std::to_string(kMaxSummaryLength) + " chars");
  if (spec.params.is_null()) spec.params = schema::none();
  if (spec.mutates) spec.lockedByExport = true;
  if (!spec.params.is_object() || spec.params.value("type", "") != "object")
    throw std::logic_error("CommandRegistry: " + spec.name + " params must be a JSON Schema of type object");
  if (!fn) throw std::logic_error("CommandRegistry: " + spec.name + " has no handler");
  // A Worker runs off the message thread, where a transaction would race with the
  // UI and the other commands. See CommandSpec.h for the pattern to use instead.
  if (spec.mutates && spec.thread == CommandThread::Worker)
    throw std::logic_error("CommandRegistry: " + spec.name + " is Worker and mutates; do the slow part in the "
                           "worker, then run a Main command through Session::callOnMainThread");
  for (const auto& name : schema::propertyNames(spec.params))
    if (schema::isReservedParamName(name))
      throw std::logic_error("CommandRegistry: " + spec.name + " declares the reserved param '" + name +
                             "' (see schema::kReservedParamNames)");
  if (entries_.count(spec.name) > 0)
    throw std::logic_error("CommandRegistry: duplicate command '" + spec.name + "'");
  addGroupAliases(spec);
  for (const auto& name : schema::propertyNames(spec.params))
    if (!schema::aliasTarget(spec.params, name).empty())
      throw std::logic_error("CommandRegistry: " + spec.name + " declares '" + name + "' as a param and as an alias");
  std::string name = spec.name;
  entries_.emplace(std::move(name), Entry{std::move(spec), std::move(fn)});
}

const CommandSpec* CommandRegistry::find(std::string_view name) const {
  const auto it = entries_.find(name);
  return it == entries_.end() ? nullptr : &it->second.spec;
}

std::vector<const CommandSpec*> CommandRegistry::list(std::string_view prefix) const {
  std::vector<const CommandSpec*> specs;
  for (const auto& entry : entries_)
    if (std::string_view(entry.first).substr(0, prefix.size()) == prefix) specs.push_back(&entry.second.spec);
  return specs;
}

std::vector<std::string> CommandRegistry::names() const {
  std::vector<std::string> out;
  out.reserve(entries_.size());
  for (const auto& entry : entries_) out.push_back(entry.first);
  return out;
}

namespace {

// The reserved `gesture` param: a string (or number) naming the gesture this call
// belongs to. Returns the key and removes the param; "" when absent.
std::string takeGestureKey(json& params, const std::string& commandName) {
  const auto it = params.find("gesture");
  if (it == params.end()) return {};
  std::string key;
  if (it->is_string())
    key = it->get<std::string>();
  else if (it->is_number())
    key = it->dump();
  else if (!it->is_null())
    throw CommandError(errc::invalid, commandName + ": param 'gesture' must be a string",
                       "Pass the same short key with every call of one drag, and a new key for the next drag.");
  params.erase(it);
  return key;
}

}  // namespace

namespace {

// See CommandSpec::lockedByExport. The export marks itself active before it copies the
// project on the message thread, so an edit either lands before that copy or is refused.
void requireNotLocked(const CommandContext& context, const CommandSpec& spec) {
  if (!spec.lockedByExport || context.engine() == nullptr) return;
  const RenderService* renderer = context.engine()->renderer();
  if (renderer == nullptr) return;
  const ExportStatus status = renderer->exportStatus();
  if (!status.active) return;
  throw CommandError(errc::state,
                     spec.name + " has to wait: an audio export is running (" +
                         std::to_string(static_cast<int>(status.fraction * 100.0)) + "%" +
                         (status.byName.empty() ? std::string() : ", started by " + status.byName) + ")",
                     "The project is locked until it ends. render.status shows how far it is; render.cancel stops it.");
}

}  // namespace

json CommandRegistry::run(CommandContext& context, std::string_view name, const json& params) const {
  const auto it = entries_.find(name);
  if (it == entries_.end()) {
    std::string hint = text::didYouMean(name, names());
    if (!hint.empty()) hint += " ";
    hint += "Run 'help' to list commands.";
    throw CommandError(errc::notFound, "Unknown command '" + std::string(name) + "'", hint);
  }
  const Entry& entry = it->second;

  try {
    json given = params.is_null() ? json::object() : params;
    std::string gestureKey;
    if (given.is_object()) gestureKey = takeGestureKey(given, entry.spec.name);
    const json normalised = schema::validate(entry.spec.params, given, entry.spec.name);
    // Inside a transaction the outermost call has been let through (runBatch checks its
    // whole list first): an export that starts meanwhile waits for the message thread.
    if (entry.spec.thread == CommandThread::Worker || !context.session().inTransaction())
      requireNotLocked(context, entry.spec);

    // Only the outermost call owns the undo step, so only it may name a gesture.
    std::optional<Session::MergeScope> gesture;
    if (!gestureKey.empty() && !context.session().inTransaction()) gesture.emplace(context.session(), gestureKey);
    // ... and the author of that step. Worker commands run off the session's thread,
    // where the session must not be touched.
    std::optional<Session::ActorScope> actor;
    if (entry.spec.thread == CommandThread::Main && !context.session().inTransaction())
      actor.emplace(context.session(), context.caller().name);

    if (!entry.spec.mutates) return entry.fn(context, normalised);

    json result;
    context.session().transact(entry.spec.name, [&](Project&) { result = entry.fn(context, normalised); });
    return result;
  } catch (const CommandError&) {
    throw;
  } catch (const std::exception& e) {
    throw CommandError(errc::internal, entry.spec.name + " failed unexpectedly: " + e.what(),
                       entry.spec.mutates ? "This is a bug in MaxDaw; the edit was rolled back." : "This is a bug in MaxDaw.");
  }
}

json CommandRegistry::runBatch(CommandContext& context, const json& commands, bool atomic) const {
  if (!commands.is_array())
    throw CommandError(errc::invalid, "batch: 'commands' must be an array",
                       R"(Pass {"commands": [{"cmd": "track.add", "params": {"name": "Piano"}}, ...]}.)");

  // Check every entry first so a typo in the last line does not cost the work of
  // running (and rolling back) everything before it.
  std::vector<std::string> commandNames;
  for (std::size_t i = 0; i < commands.size(); ++i) {
    const json& item = commands[i];
    const std::string position = "batch command #" + std::to_string(i + 1);
    if (!item.is_object() || !item.contains("cmd") || !item["cmd"].is_string())
      throw CommandError(errc::invalid, position + " must be an object with a string 'cmd'",
                         R"(Each entry looks like {"cmd": "track.add", "params": {"name": "Piano"}}.)");
    for (const auto& member : item.items())
      if (member.key() != "cmd" && member.key() != "params")
        throw CommandError(errc::invalid, position + " has unknown key '" + member.key() + "'",
                           "Only 'cmd' and 'params' are allowed; put the command's params inside 'params'.");
    const std::string commandName = item["cmd"].get<std::string>();
    const CommandSpec* spec = find(commandName);
    if (spec == nullptr) {
      std::string hint = text::didYouMean(commandName, names());
      if (!hint.empty()) hint += " ";
      throw CommandError(errc::notFound, position + ": unknown command '" + commandName + "'",
                         hint + "Nothing was run.");
    }
    if (spec->thread == CommandThread::Worker)
      throw CommandError(errc::state, position + ": " + commandName + " is long-running and cannot run inside a batch",
                         "Run it on its own, after the batch. Nothing was run.");
    if (!spec->allowInBatch)
      throw CommandError(errc::state, position + ": " + commandName + " cannot run inside a batch",
                         "Run it on its own, before or after the batch. Nothing was run.");
    requireNotLocked(context, *spec);
    commandNames.push_back(commandName);
  }

  std::string label = "batch";
  if (!commandNames.empty()) {
    label += ": " + commandNames.front();
    if (commandNames.size() > 1) label += " +" + std::to_string(commandNames.size() - 1);
  }

  static const json noParams = json::object();
  json results = json::array();
  Session& session = context.session();
  session.transact(label, [&](Project& project) {
    // All-or-nothing needs no savepoint per command: the first failure is rethrown
    // and the transaction's own snapshot undoes the lot.
    std::optional<Session::NoSavepointScope> noSavepoints;
    if (atomic) noSavepoints.emplace(session);
    const long long firstNewId = project.nextId;

    for (std::size_t i = 0; i < commands.size(); ++i) {
      const auto paramsIt = commands[i].find("params");
      const json& params = paramsIt == commands[i].end() ? noParams : *paramsIt;
      try {
        results.push_back(run(context, commandNames[i], params));
      } catch (const CommandError& e) {
        if (!atomic) {
          results.push_back(json{{"error", e.toJson()}});
          continue;
        }
        std::string hint = e.hint;
        if (!hint.empty()) hint += " ";
        // The hint was written inside the batch and may name objects that the
        // rollback is about to remove again.
        if (!e.hint.empty() && project.nextId != firstNewId)
          hint += "(That was the state inside the batch; ids from " + std::to_string(firstNewId) +
                  " up were created by it and are gone.) ";
        hint += "The batch is atomic: nothing was applied.";
        throw CommandError(e.code, "batch command #" + std::to_string(i + 1) + " failed: " + e.what(), hint);
      }
    }
  });
  return results;
}

}  // namespace maxdaw
