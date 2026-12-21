#include "cli/mcp/McpServer.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>

#include <juce_core/juce_core.h>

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

constexpr std::uintmax_t kMaxImageBytes = 4u * 1024u * 1024u;

// The MCP client may give up on a tool call after about a minute; a comment wait
// without an explicit timeout stays below that.
constexpr double kDefaultMcpWaitSec = 45;

constexpr const char* kInstructions =
    "MaxDaw is a DAW driven by commands. Call maxdaw_overview to see the open project, maxdaw_help to "
    "discover commands (no topic: all names; a group such as 'track'; a command for its params and "
    "examples) and maxdaw_run to execute one command or an atomic batch (one undo step). Ids such as "
    "t1/c4/p2/n12 are stable and never reused. Errors carry a code and a hint that says how to recover. "
    "A human may be editing the same project in the MaxDaw window; project.undo reverts the last step.\n\n"
    "Working with the human: they leave COMMENTS anchored to exact places (a track, a clip, a plugin or "
    "parameter, bars, a note range) saying what to change there. Start every session by reading the open "
    "comments assigned to you: maxdaw_comments (no arguments). Before acting on one, call maxdaw_comments "
    "with action 'get' and its id: it returns the request, its thread and the music at that spot (notes in "
    "notation with clip ids and note indices, instrument, plugin parameters). Do the work, then resolve it "
    "with action 'resolve' and a one-sentence resolution saying what you changed and where. When a decision "
    "is subjective (a sound, a voicing, how busy a part should be) do not guess: ask with action 'add', "
    "assignee 'human', tags ['question'], anchored where it applies, and wait for the answer with action "
    "'wait' (pass the cursor it returns to the next wait).";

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
      "params}, ...]}). Returns the command's JSON result, or an array of results for a batch.",
      schema::object({
          schema::str("command", "Command name, e.g. track.add"),
          schema::object("params", "Params of that command (see maxdaw_help <command>)"),
          schema::array("commands", "Batch: commands to run in order as ONE undo step")
              .items(schema::object({schema::str("cmd", "Command name").required(),
                                     schema::object("params", "Params of that command")})),
          schema::boolean("atomic", "Batch only: roll everything back when one command fails").def(true),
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
                       "Arguments are the params of the render command: see maxdaw_help with topic 'render'.",
                       std::move(render)));
  return tools;
}

void writeLine(const json& message);

class McpServer {
 public:
  explicit McpServer(HostOptions options)
      : options_(std::move(options)), allTools_(environmentVariable("MAXDAW_MCP_TOOLS") == "all") {
    identify("mcp");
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

  // JSON-RPC batches (an array of messages) exist in protocol 2025-03-26 (and plain
  // JSON-RPC 2.0 under 2024-11-05); 2025-06-18 removed them.
  bool acceptsBatches() const { return negotiated_ == "2025-03-26" || negotiated_ == "2024-11-05"; }
  const std::string& negotiatedVersion() const { return negotiated_; }

 private:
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
    client_.setIdentity(name.empty() ? "mcp" : name, options_.clientKind);
    // A connection made before initialize keeps the old identity: reconnect.
    if (client_.isConnected()) client_.close();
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
      if (name == "maxdaw_run") return textResult(dump(runTool(arguments)));
      if (name == "maxdaw_comments") return textResult(dump(commentsTool(std::move(arguments))));
      if (name == "maxdaw_write_notes") return textResult(dump(forward(kWriteNotesCommand, arguments)));
      if (name == "maxdaw_render") return renderResult(forward(kRenderCommand, arguments));
      if (name.rfind("maxdaw_", 0) != 0 && name.find('.') == std::string::npos) {
        // A per-command tool: track_add -> track.add (command names have no underscores).
        std::string command = name;
        for (auto& c : command)
          if (c == '_') c = '.';
        if (commandExists(command)) return textResult(dump(runCommand(command, arguments)));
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
    if (hasCommand) {
      const json params = arguments.contains("params") && arguments["params"].is_object() ? arguments["params"] : json::object();
      return runCommand(arguments["command"].get<std::string>(), params);
    }
    const auto atomic = arguments.find("atomic");
    if (atomic != arguments.end() && !atomic->is_boolean())
      throw CommandError(errc::invalid, "maxdaw_run: 'atomic' must be true or false, got " + dump(*atomic),
                         "Leave it out for an atomic batch (one undo step, all or nothing).");
    json commands = arguments["commands"];
    for (auto& entry : commands)
      if (entry.is_object() && entry.contains("cmd") && entry["cmd"].is_string() && entry.contains("params") &&
          entry["params"].is_object())
        entry["params"] = withAbsolutePaths(entry["cmd"].get<std::string>(), entry["params"]);
    return callHost("batch", json{{"commands", std::move(commands)}, {"atomic", atomic == arguments.end() || atomic->get<bool>()}});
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

  json runCommand(const std::string& command, const json& params) {
    return callHost(command, withAbsolutePaths(command, params));
  }

  // The host does not share our working directory: resolve relative paths here.
  json withAbsolutePaths(const std::string& command, json params) {
    if (params.empty()) return params;
    std::error_code ec;
    const std::filesystem::path here = std::filesystem::current_path(ec);
    if (ec) return params;
    return schema::absolutizePaths(paramsSchema(command), std::move(params), here);
  }

  bool commandExists(const std::string& command) {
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
    if (progressToken_.is_null()) return {};
    return [this](double fraction, const std::string& message) {
      if (fraction <= progressSent_) return;
      progressSent_ = fraction;
      writeLine(json{{"jsonrpc", "2.0"},
                     {"method", "notifications/progress"},
                     {"params", {{"progressToken", progressToken_}, {"progress", fraction}, {"total", 1.0}, {"message", message}}}});
    };
  }

  json callHost(const std::string& method, const json& params) {
    ensureConnected();
    try {
      return client_.call(method, params, 0, progressHandler());
    } catch (const CommandError& e) {
      if (e.code != errc::connection) throw;
      client_.close();
      throw CommandError(errc::connection, std::string(e.what()),
                         "The MaxDaw host went away. The next call starts a new one; reopen the project with "
                         "project.open if it had been saved.");
    }
  }

  // The server outlives hosts: someone may stop or restart the host between two
  // tool calls. Reconnect when the host we knew is no longer the one on record.
  void ensureConnected() {
    if (client_.isConnected()) {
      const auto current = findHost(options_.instance);
      if (current && current->pid == host_.pid && current->token == host_.token) return;
      client_.close();
    }
    schemas_.clear();
    host_ = connectToHost(client_, options_);
  }

  HostOptions options_;
  bool allTools_;
  std::string negotiated_;  // protocol version agreed in initialize; empty before
  RpcClient client_;
  InstanceInfo host_;
  std::map<std::string, json> schemas_;
  json progressToken_;  // of the tools/call in progress; null: the client wants none
  double progressSent_ = -1.0;
};

void writeLine(const json& message) {
  const std::string line = dump(message) + "\n";
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fflush(stdout);
}

}  // namespace

int runMcpServer(const HostOptions& options) {
#if defined(_WIN32)
  _setmode(_fileno(stdin), _O_BINARY);
#endif
  McpServer server(options);
  std::string line;
  while (std::getline(std::cin, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.find_first_not_of(" \t") == std::string::npos) continue;
    const json message = json::parse(line, nullptr, /*allow_exceptions=*/false);
    if (message.is_discarded()) {
      writeLine(McpServer::failure(nullptr, kParseError, "Parse error: each line must be one JSON-RPC 2.0 message"));
      continue;
    }
    // Never let one bad message end the session.
    const auto handleOne = [&server](const json& one) -> std::optional<json> {
      try {
        return server.handle(one);
      } catch (const std::exception& e) {
        const bool echoable = one.is_object() && one.contains("id") && (one["id"].is_string() || one["id"].is_number());
        if (!one.is_object() || !one.contains("id")) return std::nullopt;
        return McpServer::failure(echoable ? one["id"] : json(nullptr), -32603, std::string("Internal error: ") + e.what());
      }
    };
    if (!message.is_array()) {
      if (const auto response = handleOne(message)) writeLine(*response);
      continue;
    }
    if (!server.acceptsBatches()) {
      writeLine(McpServer::failure(
          nullptr, kInvalidRequest,
          "JSON-RPC batches are not supported" +
              (server.negotiatedVersion().empty() ? std::string(" before initialize")
                                                  : " by protocol version " + server.negotiatedVersion()) +
              "; send one message per line"));
      continue;
    }
    if (message.empty()) {
      writeLine(McpServer::failure(nullptr, kInvalidRequest, "An empty batch is not a request"));
      continue;
    }
    json responses = json::array();
    for (const auto& one : message)
      if (auto response = handleOne(one)) responses.push_back(std::move(*response));
    if (!responses.empty()) writeLine(responses);
  }
  return 0;
}

}  // namespace maxdaw
