#include "cli/mcp/McpServer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#include <juce_core/juce_core.h>

#include "cli/LiveClient.h"
#include "core/Version.h"
#include "core/commands/CommandError.h"
#include "core/commands/Schema.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace maxdaw {

namespace {

// Newest first; we answer with the client's version when we know it.
constexpr const char* kProtocolVersions[] = {"2025-06-18", "2025-03-26", "2024-11-05"};

constexpr int kParseError = -32700;
constexpr int kInvalidRequest = -32600;
constexpr int kMethodNotFound = -32601;
constexpr int kInvalidParams = -32602;

// Commands the two convenience tools forward to (ARCHITECTURE.md section 9).
constexpr const char* kWriteNotesCommand = "clip.write";
constexpr const char* kRenderCommand = "render";
// The commands answered while another tool call runs.
constexpr const char* kRenderStatusCommand = "render.status";
constexpr const char* kRenderCancelCommand = "render.cancel";
constexpr int kControlTimeoutMs = 30000;
constexpr auto kSentAtOnce = std::chrono::seconds(2);

constexpr std::uintmax_t kMaxImageBytes = 4u * 1024u * 1024u;

// The MCP client may give up on a tool call after about a minute; a comment wait
// without an explicit timeout stays below that.
constexpr double kDefaultMcpWaitSec = 45;

// Under 2048 characters: Claude Code cuts longer ones off (a test counts them).
constexpr const char* kInstructions =
    "MaxDaw is a DAW driven by commands. A human may be editing the same project in its window. "
    "maxdaw_overview shows the project; maxdaw_help finds commands (no topic: all names; a group: "
    "'track'; a command: params, examples); maxdaw_run runs one, or an atomic batch (one undo step). "
    "Errors carry a hint that says how to recover; ask the human before passing discard or overwrite.\n\n"
    "COMMENTS: the human's requests, anchored to exact places. Start every session with maxdaw_comments; "
    "'get' one before acting on it, then 'resolve' it with one sentence. Do not guess subjective choices: "
    "'add' a question (assignee 'human', tags ['question']) and 'wait'.\n\n"
    "AUDIO, exports too, never goes into Git or the project folder, but into the media folder, best on a "
    "separate SSD. When you start on a project run media.info, tell the human what it recommends and let them "
    "choose the drive; then media.set {root}, and media.move if the project has audio.\n\n"
    "THE HUMAN FOLLOWS YOU in MaxDaw Live and may write while you work: a second text with a result, or E_STATE "
    "when they say stop. Act on it and answer with live.reply {id, message}. Say what you do with live.say "
    "{message, step, of}; hand over finished parts and mixes with {file, part | mix}.\n\n"
    "VERSIONS: after each meaningful step run version.save {message}, in the human's language; "
    "version.restore goes back. Never push unless asked.\n\n"
    "SHOWING a project: the human double-clicks 'Open in MaxDaw.exe' in its folder. Saving puts it there; "
    "project.prepare {dir, recursive: true} gives it to existing projects. Never write .cmd, .bat or .ps1 "
    "launchers. To open the window yourself: host.showWindow, or 'maxdaw open <folder>' in a shell. What the "
    "human opens or edits there is theirs: project.open of it joins them (alreadyOpen); for another project "
    "pass a new `instance` to maxdaw_run.\n\n"
    "EXPORTS: while a render runs everything is locked (E_STATE): wait; render.status tells how far it is; "
    "render.cancel only your own.";

constexpr const char* kCommentsToolDescription =
    "Comments anchored to exact places in the project: the work queue between the human and you. "
    "action 'list' (default): open comments for you (status open, assignee agent; pass assignee 'any' or "
    "status 'all' for more), compact rows sorted by position. 'get' {id}: one comment with its thread and "
    "the music there (notes as notation + clip ids + note indices, instrument, plugin params): call it "
    "before acting. 'add' {message, track?, clip?, slot?, param?, bars? ('5-6'), bar?, at? ('5.3'), start?/end? "
    "(beats), pitchLow?/pitchHigh?, assignee?, tags?}: leave a note or ask the human (assignee 'human', "
    "tags ['question']); positions are project bars/beats even with a clip, and must lie inside that clip. "
    "'reply' {id, message}. 'resolve' {id, resolution, status? done|wontdo}: say in one sentence what you "
    "changed. 'wait' {since?, timeoutSec?, assignee?}: blocks until someone else adds, replies to or resolves "
    "a comment (each change carries the reply or resolution as 'text'); without 'since' it returns the cursor "
    "and your open comments at once. Other params are those of the comment.<action> command (maxdaw_help "
    "comment.add).";

std::string dump(const json& value) { return value.dump(-1, ' ', false, json::error_handler_t::replace); }

// A JSON-RPC level failure (bad request, unknown tool), as opposed to a command that
// ran and failed: that one is a normal tool result with isError.
struct ProtocolError {
  int code;
  std::string message;
};

json textResult(const std::string& text, bool isError = false) {
  return json{{"content", json::array({json{{"type", "text"}, {"text", text}}})}, {"isError", isError}};
}

json errorResult(const CommandError& error) { return textResult(dump(json{{"error", error.toJson()}}), true); }

json tool(const char* name, const char* description, json inputSchema) {
  return json{{"name", name}, {"description", description}, {"inputSchema", std::move(inputSchema)}};
}

json defaultTools() {
  json tools = json::array();
  tools.push_back(tool(
      "maxdaw_help",
      "Discover MaxDaw commands. No topic: every command name grouped by prefix. A group ('track'): its "
      "commands with one-line summaries. A command ('track.add'): params schema and examples; format 'text' "
      "gives the same as compact text, one line per param.",
      schema::object({schema::str("topic", "Group, prefix or full command name"),
                      schema::str("format", "json (default) or text (compact)").oneOf({"json", "text"})})));
  tools.push_back(tool(
      "maxdaw_run",
      "Run one MaxDaw command ({command, params}) or several as one atomic undo step ({commands: [{cmd, "
      "params}, ...]}). Returns the command's JSON result, or an array of results for a batch. With 'instance' "
      "this call and all later ones, of every tool, work in that MaxDaw.",
      schema::object({
          schema::str("command", "Command name, e.g. track.add"),
          schema::object("params", "Params of that command (see maxdaw_help <command>)"),
          schema::array("commands", "Batch: commands to run in order as ONE undo step")
              .items(schema::object({schema::str("cmd", "Command name").required(),
                                     schema::object("params", "Params of that command")})),
          schema::boolean("atomic", "Batch only: roll everything back when one command fails").def(true),
          schema::str("instance",
                      "Which MaxDaw to work in from now on (host.list shows the running ones; a new name starts one of your own)"),
      })));
  tools.push_back(tool("maxdaw_overview",
                       "Compact text outline of the open project: tempo, tracks, instruments, clips with ids, and "
                       "the open comments where they apply ('! n12 bars 5-6 → agent: ...'). Read it first, then "
                       "work through the comments assigned to you with maxdaw_comments.",
                       schema::none()));

  json comments = schema::object({
      schema::str("action", "What to do").oneOf({"list", "get", "add", "reply", "resolve", "wait"}).def("list"),
      schema::str("id", "Comment id (get, reply, resolve)"),
      schema::str("message", "add/reply: what you want to say"),
      schema::str("resolution", "resolve: one sentence saying what you changed (or why not)"),
      schema::str("status", "list: open (default), done, wontdo, all; resolve: done (default) or wontdo"),
      schema::str("assignee", "list/wait: whose comments (agent by default for list; 'any' = all); add: who should act"),
      schema::str("track", "Track id or 'master'"),
      schema::str("clip", "Clip id"),
      schema::str("slot", "Plugin slot id"),
      schema::any("bars", "Bars: '5' or '5-6'"),
      schema::str("at", "A point as bar.beat: '5.3'"),
      schema::array("tags", "add: e.g. ['question']").items(json{{"type", "string"}}),
      schema::integer("since", "wait: the cursor returned by the previous wait"),
      schema::num("timeoutSec", "wait: seconds to wait (default 45 here)"),
  });
  comments["additionalProperties"] = true;
  tools.push_back(tool("maxdaw_comments", kCommentsToolDescription, std::move(comments)));

  json writeNotes = schema::object(
      {schema::str("notes", "Notes in MaxDaw notation, e.g. 'C4:q!mf E4 G4 [C4 E4 G4]:h | r:q kick:e hh hh snare'")
           .required()});
  writeNotes["additionalProperties"] = true;
  tools.push_back(tool("maxdaw_write_notes",
                       "Write notes into a MIDI clip (create, replace or merge). Arguments are the params of "
                       "the clip.write command: see maxdaw_help with topic 'clip.write'.",
                       std::move(writeNotes)));

  json render = schema::none();
  render["additionalProperties"] = true;
  tools.push_back(tool("maxdaw_render",
                       "Render the project offline and return measurements (peak, RMS, LUFS, clipping, "
                       "per-track levels); a spectrogram comes back as an image when the command produces one. "
                       "Arguments are the params of the render command: see maxdaw_help with topic 'render'. While it "
                       "runs, maxdaw_run still answers render.status (how far it is) and render.cancel (stops it).",
                       std::move(render)));
  return tools;
}

void writeLine(const json& message);

// Requests are handled one after another, on the thread that calls run(). Another thread
// reads stdin, and deals at once with what makes no sense later while a tool call takes its
// time (a render can take minutes): answerNow().
class McpServer {
 public:
  explicit McpServer(HostOptions options)
      : options_(std::move(options)), allTools_(environmentVariable("MAXDAW_MCP_TOOLS") == "all") {
    identify("mcp");
    client_.onHumanMessage([this](const json& notice) { addNotice(humanMessageText(notice)); });
    client_.giveUpWhen([this] { return waits_ && isAbandoned(); });
    control_.onHumanMessage([this](const json& notice) { controlNotice_ += (controlNotice_.empty() ? "" : "\n\n") + humanMessageText(notice); });
  }

  // Until stdin ends and everything that came has been answered.
  void run() {
    std::thread reader([this] {
      readMessages();
      const std::lock_guard<std::mutex> lock(inboxMutex_);
      inputEnded_ = true;
      inputEndedAt_ = std::chrono::steady_clock::now();
      arrived_.notify_one();
    });
    while (const auto message = nextMessage()) process(*message);
    reader.join();
  }

 private:
  // One message of the client's, until it is handled. A render has its name (`render --ref`)
  // from the moment it is read, so a cancellation that follows it at once finds it, although
  // the host knows nothing of it yet.
  struct Request {
    json message;
    std::string renderRef;       // empty when it asks for no render
    std::string instance;        // the MaxDaw it switches to; empty when it names none
    bool renderStopped = false;  // the client has taken the render back
    std::string failedChoice;    // the project.new or project.open before it that failed
    std::chrono::steady_clock::time_point arrivedAt = std::chrono::steady_clock::now();
  };
  // How far the render of the request being handled is.
  enum class RenderPhase { NotAsked, Asked, Known, Over };  // Known: the host has reported progress

  // --- the reading thread ------------------------------------------------------------------

  void readMessages() {
    std::string line;
    while (std::getline(std::cin, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.find_first_not_of(" \t") == std::string::npos) continue;
      json message = json::parse(line, nullptr, /*allow_exceptions=*/false);
      try {
        if (answerNow(message)) continue;
      } catch (const std::exception&) {
        // Then it is answered in its turn, with an error if need be.
      }
      std::string renderRef = renderRefOf(message);
      std::string instance = instanceOf(message);
      const std::lock_guard<std::mutex> lock(inboxMutex_);
      Request request;
      request.message = std::move(message);
      request.renderRef = std::move(renderRef);
      request.instance = std::move(instance);
      inbox_.push_back(std::move(request));
      arrived_.notify_one();
    }
  }

  // True when the message has been dealt with. Only while another one is being handled:
  // otherwise it is as quick, and simpler, to take it in its turn.
  bool answerNow(const json& message) {
    if (!message.is_object() || !message.contains("method") || !message["method"].is_string()) return false;
    {
      const std::lock_guard<std::mutex> lock(inboxMutex_);
      if (!busy_ && inbox_.empty()) return false;
    }
    const auto& method = message["method"].get_ref<const std::string&>();
    const json params = message.value("params", json::object());
    if (method == "notifications/cancelled") {
      if (params.is_object() && params.contains("requestId")) cancelRequest(params["requestId"]);
      return true;
    }
    const auto id = message.find("id");
    if (id == message.end() || !(id->is_string() || id->is_number())) return false;
    json result = json::object();
    if (method == "tools/call") {
      const auto call = commandOf(params);
      if (!call || (call->first != kRenderStatusCommand && call->first != kRenderCancelCommand)) return false;
      try {
        std::optional<json> answer;
        const std::string instance = instanceOf(message);
        if (call->first == kRenderCancelCommand && instance.empty()) answer = cancelOwnRender(call->second);
        if (!answer) {
          if (isForAnotherInstance(instance)) return false;
          answer = callControl(call->first, call->second);
        }
        result = textResult(dump(*answer));
      } catch (const CommandError& e) {
        if (e.code == errc::connection) return false;
        result = errorResult(e);
      }
      const std::lock_guard<std::mutex> lock(controlMutex_);
      appendText(result, controlNotice_);
      controlNotice_.clear();
    } else if (method != "ping") {
      return false;
    }
    writeLine(json{{"jsonrpc", "2.0"}, {"id", *id}, {"result", std::move(result)}});
    return true;
  }

  // The command a tools/call runs, and its params. Nothing for a batch.
  static std::optional<std::pair<std::string, json>> commandOf(const json& call) {
    if (!call.is_object() || !call.contains("name") || !call["name"].is_string()) return std::nullopt;
    std::string command = call["name"].get<std::string>();
    json params = call.value("arguments", json::object());
    if (command == "maxdaw_run") {
      if (!params.is_object() || params.contains("commands") || !params.contains("command") || !params["command"].is_string())
        return std::nullopt;
      command = params["command"].get<std::string>();
      json inner = params.value("params", json::object());
      params = std::move(inner);
    } else if (command == "maxdaw_render") {
      command = kRenderCommand;
    } else {
      std::replace(command.begin(), command.end(), '_', '.');  // render_status, a per-command tool
    }
    if (!params.is_object()) params = json::object();
    return std::pair{command, params};
  }

  // The name of the render a message asks for: its caller's own, else a new one. Empty when it
  // asks for none. The renders of a JSON-RPC batch share one: they run one after another.
  static std::string renderRefOf(const json& message) {
    if (message.is_array()) {
      for (const auto& one : message)
        if (std::string ref = one.is_object() ? renderRefOf(one) : std::string(); !ref.empty()) return ref;
      return {};
    }
    if (!message.is_object() || message.value("method", json()) != "tools/call") return {};
    const auto call = commandOf(message.value("params", json::object()));
    if (!call || call->first != kRenderCommand) return {};
    const json given = call->second.value("ref", json());
    if (given.is_string() && !given.get_ref<const std::string&>().empty()) return given.get<std::string>();
    return "mcp-" + juce::Uuid().toString().substring(0, 12).toStdString();
  }

  // The MaxDaw a message switches to (maxdaw_run's `instance`), the last one in a JSON-RPC batch.
  // Empty when it names none.
  static std::string instanceOf(const json& message) {
    if (message.is_array()) {
      for (auto one = message.rbegin(); one != message.rend(); ++one)
        if (std::string instance = one->is_object() ? instanceOf(*one) : std::string(); !instance.empty()) return instance;
      return {};
    }
    if (!message.is_object() || message.value("method", json()) != "tools/call") return {};
    const json params = message.value("params", json::object());
    if (!params.is_object() || params.value("name", json()) != "maxdaw_run") return {};
    const json arguments = params.value("arguments", json::object());
    if (!arguments.is_object()) return {};
    const json instance = arguments.value("instance", json());
    return instance.is_string() ? instance.get<std::string>() : std::string();
  }

  // Whether a call read now, which names `instance` or none, has to wait: it is meant for another
  // MaxDaw than the one this connection still works in.
  bool isForAnotherInstance(std::string instance) {
    if (instance.empty()) {
      const std::lock_guard<std::mutex> lock(inboxMutex_);
      instance = currentInstance_;
      for (const auto& one : inbox_)
        if (!one.instance.empty()) instance = one.instance;
    }
    const std::lock_guard<std::mutex> lock(controlMutex_);
    return !instance.empty() && instance != options_.instance;
  }

  // render.cancel, when it means a render of this connection and not one that another client
  // of the same name has going; nothing when there is no such render here. One the host has
  // not heard of yet is kept from starting.
  std::optional<json> cancelOwnRender(const json& params) {
    const auto isMeant = [&](const std::string& ref) {
      return !ref.empty() && (params.empty() || (params.size() == 1 && params.value("ref", json()) == ref));
    };
    const json done = {{"cancelling", true}};
    std::string ref;
    {
      const std::lock_guard<std::mutex> lock(inboxMutex_);
      const bool isCurrent = isMeant(renderRef_);
      if (!isCurrent || renderPhase_ == RenderPhase::Over) {
        const auto queued = std::find_if(inbox_.begin(), inbox_.end(), [&](const Request& one) {
          return isMeant(one.renderRef) && !one.renderStopped;
        });
        if (queued != inbox_.end()) {
          queued->renderStopped = true;
          return done;
        }
        if (!isCurrent) return std::nullopt;
      }
      renderStopped_ = true;
      if (renderPhase_ == RenderPhase::NotAsked) return done;
      ref = renderRef_;
    }
    try {
      return callControl(kRenderCancelCommand, json{{"ref", ref}});
    } catch (const CommandError& e) {
      // On its way to the host: its first progress message stops it (progressHandler).
      const std::lock_guard<std::mutex> lock(inboxMutex_);
      if (e.code == errc::state && renderRef_ == ref && renderPhase_ == RenderPhase::Asked) return done;
      throw;
    }
  }

  // The client no longer wants the answer to this request.
  void cancelRequest(const json& id) {
    if (!id.is_string() && !id.is_number()) return;
    {
      const std::lock_guard<std::mutex> lock(inboxMutex_);
      if (currentId_ != id) {
        const auto waiting = std::find_if(inbox_.begin(), inbox_.end(), [&](const Request& one) {
          return one.message.is_object() && one.message.contains("method") && one.message.contains("id") && one.message["id"] == id;
        });
        if (waiting != inbox_.end()) inbox_.erase(waiting);
        return;
      }
      currentCancelled_ = true;
      renderStopped_ = true;
    }
    cancelRender();
  }

  // --- both threads ------------------------------------------------------------------------

  // Stops the render of the tool call in progress, and no other. The host may not know it
  // yet (it is being asked for right now): the render's first progress message then gets here
  // again (progressHandler).
  void cancelRender() {
    std::string ref;
    {
      const std::lock_guard<std::mutex> lock(inboxMutex_);
      if (renderPhase_ == RenderPhase::Asked || renderPhase_ == RenderPhase::Known) ref = renderRef_;
    }
    if (ref.empty()) return;
    try {
      callControl(kRenderCancelCommand, json{{"ref", ref}});
    } catch (const CommandError&) {
      // Not there yet, or it has just ended.
    }
  }

  // A text of its own: the first one stays the command's result.
  static void appendText(json& result, const std::string& text) {
    if (!text.empty()) result["content"].push_back(json{{"type", "text"}, {"text", text}});
  }

  // One command on a connection of its own, while client_ waits for a long one. Never starts
  // a host. Throws E_CONNECTION when there is none.
  json callControl(const std::string& command, const json& params) {
    const std::lock_guard<std::mutex> lock(controlMutex_);
    if (!isCurrent(control_, controlHost_)) {
      control_.close();
      const auto host = connectToRunningHost(control_, options_.instance);
      if (!host) throw CommandError(errc::connection, "No MaxDaw host is running");
      controlHost_ = *host;
    }
    return control_.call(command, params, kControlTimeoutMs);
  }

  // Whether `client` is connected to the host that is on record for our instance: someone
  // may have stopped or restarted it since.
  bool isCurrent(const RpcClient& client, const InstanceInfo& host) const {
    if (!client.isConnected()) return false;
    const auto current = findHost(options_.instance);
    return current && current->pid == host.pid && current->token == host.token;
  }

  // --- the handling thread -----------------------------------------------------------------

  std::optional<json> nextMessage() {
    std::unique_lock<std::mutex> lock(inboxMutex_);
    busy_ = false;
    currentId_ = nullptr;
    currentCancelled_ = false;
    renderRef_.clear();
    currentInstance_.clear();
    arrived_.wait(lock, [this] { return !inbox_.empty() || inputEnded_; });
    if (inbox_.empty()) return std::nullopt;
    Request request = std::move(inbox_.front());
    inbox_.pop_front();
    busy_ = true;
    arrivedAt_ = request.arrivedAt;
    if (request.message.is_object() && request.message.contains("id")) currentId_ = request.message["id"];
    renderRef_ = std::move(request.renderRef);
    currentInstance_ = std::move(request.instance);
    renderStopped_ = request.renderStopped;
    failedChoice_ = std::move(request.failedChoice);
    renderPhase_ = RenderPhase::NotAsked;
    return std::move(request.message);
  }

  void process(const json& message) {
    if (message.is_discarded()) {
      writeLine(failure(nullptr, kParseError, "Parse error: each line must be one JSON-RPC 2.0 message"));
      return;
    }
    if (!message.is_array()) {
      saidNow_.clear();
      const auto response = handleSafely(message);
      if (response && !currentCancelled_)
        writeLine(*response);
      else if (!saidNow_.empty())
        addNotice(saidNow_);  // the next call says it
      return;
    }
    // JSON-RPC batches (an array of messages) exist in protocol 2025-03-26 (and plain
    // JSON-RPC 2.0 under 2024-11-05); 2025-06-18 removed them.
    if (negotiated_ != "2025-03-26" && negotiated_ != "2024-11-05") {
      writeLine(failure(nullptr, kInvalidRequest,
                        "JSON-RPC batches are not supported" +
                            (negotiated_.empty() ? std::string(" before initialize") : " by protocol version " + negotiated_) +
                            "; send one message per line"));
      return;
    }
    if (message.empty()) {
      writeLine(failure(nullptr, kInvalidRequest, "An empty batch is not a request"));
      return;
    }
    json responses = json::array();
    for (const auto& one : message)
      if (auto response = handleSafely(one)) responses.push_back(std::move(*response));
    if (!responses.empty()) writeLine(responses);
  }

  // Never lets one bad message end the session.
  std::optional<json> handleSafely(const json& message) {
    try {
      return handle(message);
    } catch (const std::exception& e) {
      if (!message.is_object() || !message.contains("id")) return std::nullopt;
      const bool echoable = message["id"].is_string() || message["id"].is_number();
      return failure(echoable ? message["id"] : json(nullptr), -32603, std::string("Internal error: ") + e.what());
    }
  }

  // Handles one incoming message; nullopt = nothing to send (a notification).
  std::optional<json> handle(const json& message) {
    // JSON-RPC ids are strings, numbers or null; anything else is never echoed.
    const bool validId = message.is_object() && message.contains("id") &&
                         (message["id"].is_string() || message["id"].is_number() || message["id"].is_null());
    if (!message.is_object() || !message.contains("method") || !message["method"].is_string()) {
      // A response to something we never asked, or garbage.
      if (message.is_object() && !message.contains("method") && (message.contains("result") || message.contains("error")))
        return std::nullopt;
      return failure(validId ? message["id"] : json(nullptr), kInvalidRequest,
                     "Expected a JSON-RPC 2.0 request object with a string 'method'");
    }
    if (message.contains("id") && !validId)
      return failure(nullptr, kInvalidRequest, "A request 'id' must be a string, a number or null");
    const bool isNotification = !message.contains("id");
    const json id = isNotification ? json(nullptr) : message["id"];
    const std::string method = message["method"].get<std::string>();
    static const json noParams = json::object();
    const json& params = message.contains("params") && message["params"].is_object() ? message["params"] : noParams;

    try {
      json result = dispatch(method, params);
      if (isNotification) return std::nullopt;
      return json{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}};
    } catch (const ProtocolError& e) {
      if (isNotification) return std::nullopt;
      return failure(id, e.code, e.message);
    }
  }

  static json failure(const json& id, int code, const std::string& message) {
    return json{{"jsonrpc", "2.0"}, {"id", id}, {"error", json{{"code", code}, {"message", message}}}};
  }

  json dispatch(const std::string& method, const json& params) {
    if (method == "initialize") return initialize(params);
    if (method == "ping") return json::object();
    if (method == "tools/list") return json{{"tools", listTools()}};
    if (method == "tools/call") return callTool(params);
    if (method.rfind("notifications/", 0) == 0) return json::object();
    throw ProtocolError{kMethodNotFound, "Method not found: " + method};
  }

  // The name comments and undo steps are attributed to: --author / MAXDAW_AUTHOR when
  // given, otherwise the MCP client's own name ("claude-code").
  void identify(const std::string& clientName) {
    const std::string name = !options_.clientName.empty() ? options_.clientName : clientName;
    // A connection made before initialize keeps the old identity: reconnect.
    clientName_ = name.empty() ? "mcp" : name;
    client_.setIdentity(clientName_, options_.clientKind);
    client_.close();
    const std::lock_guard<std::mutex> lock(controlMutex_);
    control_.setIdentity(name.empty() ? "mcp" : name, options_.clientKind);
    control_.close();
  }

  json initialize(const json& params) {
    const auto requestedIt = params.find("protocolVersion");
    if (requestedIt != params.end() && !requestedIt->is_string())
      throw ProtocolError{kInvalidParams, "initialize: 'protocolVersion' must be a string such as \"2025-06-18\""};
    if (const auto info = params.find("clientInfo"); info != params.end() && info->is_object()) {
      const auto name = info->find("name");
      if (name != info->end() && name->is_string())
        identify(juce::String::fromUTF8(name->get_ref<const std::string&>().c_str()).trim().substring(0, 64).toStdString());
    }
    std::string version = kProtocolVersions[0];
    const std::string requested = requestedIt != params.end() ? requestedIt->get<std::string>() : std::string();
    for (const char* known : kProtocolVersions)
      if (requested == known) version = known;
    negotiated_ = version;
    return json{{"protocolVersion", version},
                {"capabilities", json{{"tools", json{{"listChanged", false}}}}},
                {"serverInfo", json{{"name", "maxdaw"}, {"version", kVersion}}},
                {"instructions", kInstructions}};
  }

  json listTools() {
    json tools = defaultTools();
    if (!allTools_) return tools;
    // MAXDAW_MCP_TOOLS=all: every command as its own tool ("track.add" -> track_add).
    // This is the one case that needs the host before the first call.
    try {
      const json index = callHost("help", json::object());
      std::vector<std::string> names;
      const json topLevel = index.value("commands", json::array());
      const json groups = index.value("groups", json::object());
      for (const auto& name : topLevel) names.push_back(name.get<std::string>());
      for (const auto& group : groups.items())
        for (const auto& name : group.value()) names.push_back(group.key() + "." + name.get<std::string>());
      for (const auto& name : names) {
        const json spec = callHost("help", json{{"topic", name}});
        std::string toolName = name;
        for (auto& c : toolName)
          if (c == '.') c = '_';
        // "aliases" is MaxDaw's own keyword; a tool schema keeps to plain JSON Schema.
        json inputSchema = spec.value("params", schema::none());
        inputSchema.erase("aliases");
        tools.push_back(json{{"name", toolName}, {"description", spec.value("summary", name)}, {"inputSchema", inputSchema}});
      }
    } catch (const CommandError&) {
      // No host: the default tools still work once one can be started.
    }
    return tools;
  }

  json callTool(const json& params) {
    json result = runNamedTool(params);
    saidNow_ = std::exchange(notice_, {});
    appendText(result, saidNow_);
    return result;
  }

  json runNamedTool(const json& params) {
    if (!params.contains("name") || !params["name"].is_string())
      throw ProtocolError{kInvalidParams, "tools/call needs a string 'name'"};
    const std::string name = params["name"].get<std::string>();
    json arguments = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : json::object();
    const ProgressScope progress(*this, params);

    try {
      if (name == "maxdaw_help") {
        const json help = runCommand("help", arguments);
        if (arguments.contains("format") && arguments["format"] == "text" && help.contains("text") && help["text"].is_string())
          return textResult(help["text"].get<std::string>());
        return textResult(dump(help));
      }
      if (name == "maxdaw_overview") {
        const json overview = runCommand("project.overview", json::object());
        return textResult(overview.value("text", dump(overview)));
      }
      if (name == "maxdaw_run") return runTool(arguments);
      if (name == "maxdaw_comments") return textResult(dump(commentsTool(std::move(arguments))));
      if (name == "maxdaw_write_notes") return textResult(dump(forward(kWriteNotesCommand, arguments)));
      if (name == "maxdaw_render") return renderResult(forward(kRenderCommand, arguments));
      if (name.rfind("maxdaw_", 0) != 0 && name.find('.') == std::string::npos) {
        // A per-command tool: track_add -> track.add (command names have no underscores).
        std::string command = name;
        for (auto& c : command)
          if (c == '_') c = '.';
        if (isLiveCommand(command) || commandExists(command)) return textResult(dump(runCommand(command, arguments)));
      }
    } catch (const CommandError& e) {
      return errorResult(e);
    }
    throw ProtocolError{kInvalidParams, "Unknown tool: " + name};
  }

  json runTool(const json& arguments) {
    const bool hasCommand = arguments.contains("command") && arguments["command"].is_string();
    const bool hasBatch = arguments.contains("commands") && arguments["commands"].is_array();
    if (hasCommand == hasBatch)
      throw CommandError(errc::invalid, "maxdaw_run needs either 'command' (one command) or 'commands' (a batch)",
                         R"(Examples: {"command":"track.add","params":{"name":"Piano"}} or )"
                         R"({"commands":[{"cmd":"track.add","params":{"name":"Bass"}}]}.)");
    const auto atomic = arguments.find("atomic");
    if (hasBatch && atomic != arguments.end() && !atomic->is_boolean())
      throw CommandError(errc::invalid, "maxdaw_run: 'atomic' must be true or false, got " + dump(*atomic),
                         "Leave it out for an atomic batch (one undo step, all or nothing).");
    const auto instance = arguments.find("instance");
    const std::string switched = instance == arguments.end() ? std::string() : switchTo(*instance);

    json result;
    try {
      if (hasCommand) {
        const json params = arguments.contains("params") && arguments["params"].is_object() ? arguments["params"] : json::object();
        result = textResult(dump(runCommand(arguments["command"].get<std::string>(), params)));
      } else {
        json commands = arguments["commands"];
        for (auto& entry : commands)
          if (entry.is_object() && entry.contains("cmd") && entry["cmd"].is_string() && entry.contains("params") &&
              entry["params"].is_object())
            entry["params"] = withAbsolutePaths(entry["cmd"].get<std::string>(), entry["params"]);
        result = textResult(dump(callHost(
            "batch", json{{"commands", std::move(commands)}, {"atomic", atomic == arguments.end() || atomic->get<bool>()}})));
      }
    } catch (const CommandError& e) {
      result = errorResult(e);
    }
    // A text of its own: the first one stays the command's JSON. A command that failed has
    // switched all the same.
    appendText(result, switched);
    return result;
  }

  // From now on every tool works in this MaxDaw. Returns what to tell the client; nothing when
  // it is the one it works in already.
  std::string switchTo(const json& instance) {
    if (!instance.is_string() || !isValidInstanceName(instance.get<std::string>()))
      throw CommandError(errc::invalid, "maxdaw_run: 'instance' must be the name of a MaxDaw, got " + dump(instance),
                         "host.list shows the running ones. A name has 1-64 characters from A-Z a-z 0-9 _ - .");
    const std::string name = instance.get<std::string>();
    if (name == options_.instance) return {};
    const std::string before = options_.instance;
    {
      const std::lock_guard<std::mutex> lock(controlMutex_);
      options_.instance = name;
      control_.close();
    }
    client_.close();
    markWaiting({});  // they name another MaxDaw, or follow a call that does
    const bool running = findHost(name) || startingHost(name, instancesDirectory());
    return "Now working in the MaxDaw " + name + (running ? "" : ", which was not running: a new one, with an empty project") +
           ". All later calls go there (before: " + before + ")." +
           (running ? "" : " When you are done there: host.quit {\"save\": true}.");
  }

  // maxdaw_comments: {action, ...} -> comment.<action> with the rest as its params.
  json commentsTool(json arguments) {
    std::string action = "list";
    if (const auto it = arguments.find("action"); it != arguments.end()) {
      if (!it->is_string())
        throw CommandError(errc::invalid, "maxdaw_comments: 'action' must be a string",
                           "One of: list, get, add, reply, resolve, wait.");
      action = it->get<std::string>();
      arguments.erase(it);
    }
    static const char* const actions[] = {"list", "get", "add", "reply", "resolve", "wait"};
    if (std::find(std::begin(actions), std::end(actions), action) == std::end(actions))
      throw CommandError(errc::invalid, "maxdaw_comments: unknown action '" + action + "'",
                         "One of: list, get, add, reply, resolve, wait. Other comment commands (set, reopen, "
                         "remove) run through maxdaw_run.");
    // The comment commands call it 'message' ('text' is a CLI flag); take either.
    if (const auto it = arguments.find("text"); it != arguments.end() && !arguments.contains("message")) {
      json value = *it;
      arguments.erase(it);
      arguments["message"] = std::move(value);
    }
    // "at" is bar.beat text; a number such as 5.3 means the same.
    if (const auto it = arguments.find("at"); it != arguments.end() && it->is_number()) *it = it->dump();
    if (action == "list") {
      if (!arguments.contains("status")) arguments["status"] = "open";
      if (!arguments.contains("assignee")) arguments["assignee"] = "agent";
    }
    if (action == "wait" && !arguments.contains("timeoutSec")) arguments["timeoutSec"] = kDefaultMcpWaitSec;
    return runCommand("comment." + action, arguments);
  }

  // maxdaw_write_notes / maxdaw_render: the tool is a fixed name for a command.
  json forward(const char* command, const json& arguments) {
    try {
      return runCommand(command, arguments);
    } catch (const CommandError& e) {
      if (e.code != errc::notFound || std::string(e.what()).find("Unknown command") == std::string::npos) throw;
      throw CommandError(errc::unsupported, std::string("This MaxDaw host has no '") + command + "' command",
                         "This build lacks that part of the engine; maxdaw_help lists the commands it has.");
    }
  }

  static json renderResult(const json& result) {
    json out = textResult(dump(result));
    // The render command reports a spectrogram it wrote as {"spectrogram": "<png path>"}.
    if (result.is_object() && result.contains("spectrogram") && result["spectrogram"].is_string()) {
      const std::filesystem::path file = files::fromUtf8(result["spectrogram"].get<std::string>());
      std::error_code ec;
      const auto size = std::filesystem::file_size(file, ec);
      if (!ec && size > 0 && size <= kMaxImageBytes) {
        try {
          const auto bytes = files::readBytes(file);
          out["content"].push_back(json{{"type", "image"},
                                        {"mimeType", "image/png"},
                                        {"data", juce::Base64::toBase64(bytes.data(), bytes.size()).toStdString()}});
        } catch (const CommandError&) {
          // The measurements are still worth returning without the picture.
        }
      }
    }
    return out;
  }

  void addNotice(const std::string& text) { notice_ += (notice_.empty() ? "" : "\n\n") + text; }

  json runCommand(const std::string& command, const json& params) {
    if (isLiveCommand(command)) {
      HostOptions me = options_;
      if (me.clientName.empty()) me.clientName = clientName_;
      return runLiveCommand(command, params, me, [this] { return !isAbandoned(); });
    }
    return callHost(command, withAbsolutePaths(command, params));
  }

  // The host does not share our working directory: resolve relative paths here.
  json withAbsolutePaths(const std::string& command, json params) {
    requireSameProject(command);  // before help, which would start a MaxDaw that has ended
    if (params.empty()) return params;
    std::error_code ec;
    const std::filesystem::path here = std::filesystem::current_path(ec);
    if (ec) return params;
    return schema::absolutizePaths(paramsSchema(command), std::move(params), here);
  }

  bool commandExists(const std::string& command) {
    requireSameProject(command);
    try {
      return callHost("help", json{{"topic", command}}).value("name", "") == command;
    } catch (const CommandError& e) {
      if (e.code == errc::connection) throw;
      return false;
    }
  }

  const json& paramsSchema(const std::string& command) {
    const auto cached = schemas_.find(command);
    if (cached != schemas_.end()) return cached->second;
    json schema = json::object();
    try {
      const json spec = callHost("help", json{{"topic", command}});
      if (spec.is_object() && spec.value("name", "") == command && spec.contains("params")) schema = spec["params"];
    } catch (const CommandError& e) {
      if (e.code == errc::connection) throw;
    }
    return schemas_.emplace(command, std::move(schema)).first->second;
  }

  // A client that wants progress puts a token in tools/call's params._meta; while
  // that call runs, the host's progress notifications go out as MCP
  // notifications/progress for it (only ever increasing, as MCP requires).
  class ProgressScope {
   public:
    ProgressScope(McpServer& server, const json& params) : server_(server) {
      const auto meta = params.find("_meta");
      if (meta == params.end() || !meta->is_object()) return;
      const auto token = meta->find("progressToken");
      if (token != meta->end() && (token->is_string() || token->is_number_integer())) {
        server_.progressToken_ = *token;
        server_.progressSent_ = -1.0;
      }
    }
    ~ProgressScope() { server_.progressToken_ = nullptr; }
    ProgressScope(const ProgressScope&) = delete;
    ProgressScope& operator=(const ProgressScope&) = delete;

   private:
    McpServer& server_;
  };

  RpcClient::ProgressHandler progressHandler() {
    return [this](double fraction, const std::string& message) {
      bool stopped = false;
      {
        const std::lock_guard<std::mutex> lock(inboxMutex_);
        if (renderPhase_ == RenderPhase::Asked) renderPhase_ = RenderPhase::Known;
        stopped = renderStopped_;
      }
      if (stopped) return cancelRender();
      if (progressToken_.is_null() || fraction <= progressSent_) return;
      progressSent_ = fraction;
      writeLine(json{{"jsonrpc", "2.0"},
                     {"method", "notifications/progress"},
                     {"params", {{"progressToken", progressToken_}, {"progress", fraction}, {"total", 1.0}, {"message", message}}}});
    };
  }

  // Nobody waits for the answer to the present message. A client that ends closes stdin; one that
  // has written all its calls at once has closed it too, right after them, and still wants the
  // answers.
  bool isAbandoned() {
    const std::lock_guard<std::mutex> lock(inboxMutex_);
    return currentCancelled_ || (inputEnded_ && inputEndedAt_ > arrivedAt_ + kSentAtOnce);
  }

  // The host is asked for the render now, under the name the reading thread gave it. Throws
  // E_CANCELLED when the client has taken it back.
  void askForRender(json& params) {
    // A host of an older version does not know the param.
    const bool named = params.contains("ref") || paramsSchema(kRenderCommand).value("/properties/ref"_json_pointer, json()).is_object();
    const std::lock_guard<std::mutex> lock(inboxMutex_);
    if (renderStopped_)
      throw CommandError(errc::cancelled, "The export was cancelled", "Nothing was written; an older file of that name is as it was.");
    if (named && !params.contains("ref")) params["ref"] = renderRef_;
    renderPhase_ = RenderPhase::Asked;
  }

  json callHost(const std::string& method, json params) {
    const bool isRender = method == kRenderCommand && params.is_object();
    if (isRender) askForRender(params);
    const juce::ScopeGuard over{[&] {
      const std::lock_guard<std::mutex> lock(inboxMutex_);
      if (isRender) renderPhase_ = RenderPhase::Over;
    }};
    // (A refused help call would be taken for a command without params: paramsSchema.)
    if (currentCancelled_ && method != "help") throw CommandError(errc::cancelled, "The client cancelled the call");
    requireSameProject(method);
    ensureConnected();
    requireSameProject(method);  // of a MaxDaw that was still starting, or that this has started
    if (worksInProject(method)) projects_.try_emplace(options_.instance, openProject());
    waits_ = method == "comment.wait";
    const juce::ScopeGuard answered{[&] { waits_ = false; }};
    try {
      json result = client_.call(method, params, 0, progressHandler());
      followProject(method);
      if (opensProject(method)) markWaiting({});
      return result;
    } catch (const CommandError& e) {
      if (opensProject(method)) markWaiting(method);
      if (e.code != errc::connection) throw;
      client_.close();
      throw CommandError(errc::connection, std::string(e.what()),
                         "The MaxDaw host went away. project.open (when the project had been saved) or project.new "
                         "starts a new one.");
    }
  }

  InstanceProject openProject() const { return readInstanceProject(options_.instance, instancesDirectory()); }

  // Commands about no project, and those that choose one.
  static bool worksInProject(const std::string& method) {
    return method != "help" && !choosesProject(method) && method.rfind("host.", 0) != 0;
  }
  // The calls after these work in what is open then. An overview shows what that is.
  static bool choosesProject(const std::string& method) { return opensProject(method) || method == "project.overview"; }
  static bool opensProject(const std::string& method) { return method == "project.open" || method == "project.new"; }

  // Calls that were sent together with a project.new or project.open are meant for that
  // project. When it fails (`failed`), they must not go into the one that is still open.
  // Those that the client sends once it knows are not in the inbox yet.
  void markWaiting(const std::string& failed) {
    const std::lock_guard<std::mutex> lock(inboxMutex_);
    failedChoice_ = failed;
    for (auto& request : inbox_) request.failedChoice = failed;
  }

  static bool isSameProject(const InstanceProject& mine, const InstanceProject& now) {
    return now.pid != 0 && now.pid == mine.pid && now.opened == mine.opened;
  }

  // Between two calls the human may close the window (its MaxDaw ends with it, and the next
  // call would start an empty one) or open another song in it. The client cannot see that, and
  // would go on writing into the wrong project. It may have sent several calls at once, so all
  // are refused until one of them chooses a project.
  void requireSameProject(const std::string& method) const {
    if (!worksInProject(method)) return;
    if (!failedChoice_.empty())
      throw CommandError(errc::state, failedChoice_ + " failed, and this call was sent together with it: it was not done",
                         "It would have gone into the project that is still open. Read why " + failedChoice_ + " failed, then send it again.");
    if (const auto gone = projectGone()) throw CommandError(errc::state, gone->what, "Nothing was done, and nothing will be until you choose. " + gone->wayOn);
  }

  struct Gone {
    std::string what;
    std::string wayOn;
  };
  // Says so when what the client worked in is not open any more, or not as it was.
  std::optional<Gone> projectGone() const {
    const auto known = projects_.find(options_.instance);
    if (known == projects_.end()) return std::nullopt;
    const InstanceProject& mine = known->second;
    const InstanceProject now = openProject();
    if (isSameProject(mine, now)) return std::nullopt;
    const bool running = findHost(options_.instance).has_value();
    // One of 0.3.0 does not say what it has open, nor one that has only begun to start.
    if (now.opened == 0 && (running || startingHost(options_.instance, instancesDirectory()))) return std::nullopt;

    // The human may have saved it, also under another name, since the last call.
    std::filesystem::path folder = mine.directory;
    if (const InstanceProject last = lastInstanceProject(options_.instance, instancesDirectory()); isSameProject(mine, last)) folder = last.directory;
    if (!folder.empty() && files::nameKey(folder) == files::nameKey(now.directory))
      return Gone{files::toUtf8(folder) + " was opened again since your last call: edits that were not saved then are gone, and ids may name other things now",
                  "project.overview shows it as it is now; the calls after it work there."};
    return Gone{(folder.empty() ? "The project you worked in, which had not been saved at your last call," : files::toUtf8(folder)) +
                    " is no longer open in the MaxDaw " + options_.instance +
                    (!running                  ? ", which has ended (its window was closed)"
                     : now.directory.empty() ? ", which has a new project open"
                                               : ", which now has " + files::toUtf8(now.directory) + " open"),
                (folder.empty() ? std::string("If the human saved it, ask them where, and go on with project.open. ")
                                : "To go on with it: project.open {\"dir\": \"" + files::toUtf8(folder) + "\"}. ") +
                    (running ? "project.overview shows what is open now; the calls after it work there." : "project.new begins another one.")};
  }

  // After a call that worked.
  void followProject(const std::string& method) {
    if (method == "host.quit") {
      projects_.erase(options_.instance);  // the client's own doing
      return;
    }
    if (method == "project.overview")
      if (const auto gone = projectGone()) addNotice(gone->what + ". This is what is open now, and later calls work in it.");
    const InstanceProject now = openProject();
    const auto mine = projects_.find(options_.instance);
    // What the human opened while the call ran (comment.wait) is not taken over. A restored
    // version is opened again, by the client itself.
    if (choosesProject(method) || method == "version.restore" || (mine != projects_.end() && isSameProject(mine->second, now)))
      projects_[options_.instance] = now;
  }

  // The server outlives hosts: someone may stop or restart the host between two
  // tool calls. Reconnect when the host we knew is no longer the one on record.
  void ensureConnected() {
    if (isCurrent(client_, host_)) return;
    client_.close();
    schemas_.clear();
    host_ = connectToHost(client_, options_);
  }

  HostOptions options_;
  bool allTools_;
  std::string clientName_ = "mcp";
  std::string negotiated_;  // protocol version agreed in initialize; empty before
  RpcClient client_;
  bool waits_ = false;  // the call that runs does nothing else: it can be left at any moment
  InstanceInfo host_;
  std::map<std::string, InstanceProject> projects_;  // what the client works in, by instance
  std::string failedChoice_;  // see Request; of the one being handled
  std::string notice_;   // for the client, next to the result of the call that runs, or of the next one
  std::string saidNow_;  // the one that goes with the present answer
  std::map<std::string, json> schemas_;
  json progressToken_;  // of the tools/call in progress; null: the client wants none
  double progressSent_ = -1.0;

  std::mutex inboxMutex_;  // guards the members below, up to renderPhase_
  std::condition_variable arrived_;
  std::deque<Request> inbox_;
  bool inputEnded_ = false;
  std::chrono::steady_clock::time_point inputEndedAt_;
  bool busy_ = false;  // a message taken from the inbox is being handled
  std::chrono::steady_clock::time_point arrivedAt_;  // when it came, maybe long before
  json currentId_;     // its id, null without one
  std::string renderRef_;        // see Request, for this message
  std::string currentInstance_;  // the same
  bool renderStopped_ = false;
  RenderPhase renderPhase_ = RenderPhase::NotAsked;
  std::atomic<bool> currentCancelled_{false};  // the client does not want its answer any more

  // Guards the ones below (callControl), and options_.instance, which the handling thread changes.
  std::mutex controlMutex_;
  RpcClient control_;
  InstanceInfo controlHost_;
  std::string controlNotice_;  // what the human said with the answers of control_
};

// Responses and progress come from both threads: one line at a time.
void writeLine(const json& message) {
  static std::mutex mutex;
  const std::lock_guard<std::mutex> lock(mutex);
  const std::string line = dump(message) + "\n";
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fflush(stdout);
}

}  // namespace

int runMcpServer(const HostOptions& options) {
#if defined(_WIN32)
  _setmode(_fileno(stdin), _O_BINARY);
#endif
  McpServer(options).run();
  return 0;
}

}  // namespace maxdaw
