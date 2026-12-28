// maxdaw: the command-line front-end. A thin client: it finds (or starts) a
// maxdaw-host, sends one command over RPC and prints the JSON result.
//
//   stdout  the result, JSON only (compact; --pretty indents; --text prints a
//           result's "text" member raw)
//   stderr  {"error":{"code","message","hint"}}; progress of long commands when
//           stderr is a terminal (one line, rewritten) or --progress is given
//           (then a JSON line per second: {"progress":0.42,"message":"..."})
//   exit    0 ok | 1 command failed (or --timeout expired) | 2 usage | 3 host unreachable

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <map>
#include <sstream>

#include <juce_core/juce_core.h>

#include "cli/HostConnection.h"
#include "cli/LiveClient.h"
#include "cli/mcp/McpServer.h"
#include "core/Version.h"
#include "core/commands/ArgParser.h"
#include "core/commands/CommandError.h"
#include "core/commands/Schema.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace maxdaw {

namespace {

constexpr int kExitOk = 0;
constexpr int kExitCommandFailed = 1;
constexpr int kExitUsage = 2;
constexpr int kExitHostUnreachable = 3;

// The window's first start can take many seconds (graphics initialisation).
constexpr int kShowWindowTimeoutMs = 60000;
// 'maxdaw open' waits for the window, and so for every plugin of the project.
constexpr int kOpenTimeoutMs = 180000;
constexpr double kMaxTimeoutSeconds = 86400.0;

constexpr const char* kUsage = R"(maxdaw - agent-first DAW, command-line client

  maxdaw <command> [--param value ...] [--json '{...}']   run one command
  maxdaw batch [--file cmds.jsonl] [--no-atomic]           many commands, one undo step (stdin by default)
  maxdaw help [group|command]                              list commands / show params and examples
  maxdaw open <folder|project.json>                        show a project to the human, in a window
  maxdaw host start [--gui] [--project <dir>]              start the host (or show its window: --gui)
  maxdaw host stop [--save|--discard]                      stop it; unsaved changes need one of the two
  maxdaw host status                                       is it running, which project is open
  maxdaw host list                                         every running host and its project
  maxdaw live                                              the window in which the human follows the agents
  maxdaw mcp                                               stdio MCP server (tools: maxdaw_run, maxdaw_help, ...)

Commands are group.verb (track.add); 'maxdaw track add' means the same. Params come from
each command's schema: --volumeDb -6, booleans as --mute / --no-mute, arrays and objects
as JSON. Relative paths are resolved against the current directory.
A headless host is started automatically when none is running, by every command (help
too: the host owns the command list) except 'host status', 'host list', 'host stop' and
live.*, which never start one; 'maxdaw host start --gui' opens the window on it so a human can watch
and edit the same project. The human needs none of this: every saved project folder has an
"Open in MaxDaw.exe" to double-click.

Options (anywhere on the line):
  --instance <name>   talk to this host instance (default: $MAXDAW_INSTANCE or "default")
  --pretty            indent the JSON result
  --text              print the result's "text" member raw (e.g. project.overview); with
                      help, a command's params as one line each instead of JSON Schema
  --timeout <sec>     give up waiting for the result after this long (default: no limit);
                      then E_TIMEOUT, exit 1: the host may still finish the command
  --author <name>     who you are: author of your comments, "by" of your undo steps
                      (default: $MAXDAW_AUTHOR or "cli")
  --as agent|human    what you are (default: $MAXDAW_AUTHOR_KIND or agent)
  --no-autostart      fail (exit 3) instead of starting a host (also --noAutostart)
  --progress          report progress of long commands (render, analyze, plugin.scan,
                      selftest.plugins) on stderr even when it is not a terminal
  --version           print the client version

Batch lines are either JSON ({"cmd":"track.add","params":{"name":"Bass"}}) or CLI style
(track.add --name Bass); blank lines and lines starting with # are skipped.

Output: stdout = JSON result. stderr = {"error":{"code","message","hint"}}, progress
(a line rewritten in place on a terminal; JSON lines {"progress","message"} with --progress),
and {"human":{"messages","hint"}} when the human told you something meanwhile: read it.
Exit codes: 0 ok, 1 command failed (or --timeout expired), 2 usage error, 3 host unreachable.
Any command with --help shows its params and examples ('maxdaw help <command>').
)";

constexpr const char* kHostUsage = R"(maxdaw host - start, stop or inspect the host of an instance

  maxdaw host start [--gui] [--project <dir>]   start a host (headless unless --gui); when one is
                                                already running, --gui opens its window
  maxdaw host stop [--save|--discard]           stop it; unsaved changes need one of the two.
                                                --save --overwrite also replaces a project.json
                                                that another program changed meanwhile. For an agent
                                                it is E_STATE while a human works in its window
  maxdaw host status                            is it running, which project is open
  maxdaw host list                              every running host: [{"instance","pid","project",
                                                "dir","version"}]

'host status', 'host list' and 'host stop' never start a host. Global options (--instance, --pretty, ...)
apply as usual; see 'maxdaw --help'.
)";

constexpr const char* kOpenUsage = R"(maxdaw open - show a project to the human, in a MaxDaw window

  maxdaw open <folder|project.json>

Does what a double-click on "Open in MaxDaw.exe" in the project folder does, and waits until
the window is up: a host that has the project open shows its window; otherwise the instance
opens it (--instance, default "default") when it is not running or not in use yet; otherwise
a new instance named after the project does. Nobody's open work is replaced and a project is
never open twice. Prints {"instance","pid","project","window","started"}: pass that instance
to the next commands (--instance) to work in the window the human sees. "started" is false
when the host was running already. --timeout <sec> changes how long to wait (default 180).
)";

constexpr const char* kBatchUsage = R"(maxdaw batch - run many commands as one undo step

  maxdaw batch [--file cmds.jsonl] [--no-atomic]   commands from the file, or from stdin

One command per line, either JSON ({"cmd":"track.add","params":{"name":"Bass"}}) or CLI
style (track.add --name Bass); blank lines and lines starting with # are skipped. Atomic by
default: the first failure undoes the whole batch. --no-atomic runs every line and reports
each result; the exit code is 1 when any of them failed.
)";

constexpr const char* kMcpUsage = R"(maxdaw mcp - Model Context Protocol server on stdin/stdout

  maxdaw mcp [--instance <name>] [--author <name>]

Speaks MCP (JSON-RPC 2.0, one message per line) on stdin/stdout and drives the host of the
instance, starting it when needed. The client can go to another one with the "instance" of
the tool maxdaw_run. Register it with an MCP client as the command
'maxdaw mcp'; docs/MCP.md has the tools and the setup for common clients.
)";

struct GlobalOptions {
  HostOptions host;
  bool pretty = false;
  bool text = false;
  bool progress = false;  // --progress: report progress even when stderr is not a terminal
  int timeoutMs = 0;
};

// ---------------------------------------------------------------------------
// Output
// ---------------------------------------------------------------------------

// The identity this CLI call carries to the host.
void identify(RpcClient& client, const GlobalOptions& options) {
  client.setIdentity(options.host.clientName.empty() ? "cli" : options.host.clientName, options.host.clientKind);
  // What the human says in MaxDaw Live: one JSON line on stderr, for stdout is the result.
  client.onHumanMessage([](const json& notice) {
    json said = notice;
    said.erase("id");  // the request's
    const std::string line = json{{"human", std::move(said)}}.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
    std::fwrite(line.data(), 1, line.size(), stderr);
    std::fflush(stderr);
  });
}

void writeStdout(const std::string& text) {
  std::fwrite(text.data(), 1, text.size(), stdout);
  std::fflush(stdout);
}

void printResult(const json& result, const GlobalOptions& options) {
  if (options.text && result.is_object() && result.contains("text") && result["text"].is_string()) {
    std::string text = result["text"].get<std::string>();
    if (text.empty() || text.back() != '\n') text += '\n';
    writeStdout(text);
    return;
  }
  writeStdout(result.dump(options.pretty ? 2 : -1, ' ', false, json::error_handler_t::replace) + "\n");
}

bool stderrIsTerminal() {
#if defined(_WIN32)
  return _isatty(_fileno(stderr)) != 0;
#else
  return isatty(fileno(stderr)) != 0;
#endif
}

// Shows the host's progress notifications on stderr; stdout stays the result alone.
// On a terminal: one status line rewritten in place and wiped at the end. With
// --progress and no terminal (an agent's pipe, a log file): one JSON line per second
// at most, plus the first and the final one, to keep a reader's input small.
class ProgressPrinter {
 public:
  explicit ProgressPrinter(const GlobalOptions& options)
      : terminal_(stderrIsTerminal()), enabled_(terminal_ || options.progress) {}
  ~ProgressPrinter() { clear(); }
  ProgressPrinter(const ProgressPrinter&) = delete;
  ProgressPrinter& operator=(const ProgressPrinter&) = delete;

  // The handler to give RpcClient::call; empty when progress is not wanted.
  RpcClient::ProgressHandler handler() {
    if (!enabled_) return {};
    return [this](double fraction, const std::string& message) { show(fraction, message); };
  }

  // Removes the status line, so what follows on stderr starts on a clean line.
  void clear() {
    if (!terminal_ || shownWidth_ == 0) return;
    write("\r" + std::string(static_cast<std::size_t>(shownWidth_), ' ') + "\r");
    shownWidth_ = 0;
  }

 private:
  // Wider lines wrap, and a wrapped line cannot be rewritten in place.
  static constexpr int kMaxWidth = 78;

  void show(double fraction, const std::string& message) {
    const int percent = static_cast<int>(std::lround(std::clamp(fraction, 0.0, 1.0) * 100.0));
    if (!terminal_) {
      const auto now = std::chrono::steady_clock::now();
      if (printedAny_ && fraction < 1.0 && now - lastPrinted_ < std::chrono::seconds(1)) return;
      printedAny_ = true;
      lastPrinted_ = now;
      write(json{{"progress", std::round(fraction * 1000.0) / 1000.0}, {"message", message}}.dump(
                -1, ' ', false, json::error_handler_t::replace) +
            "\n");
      return;
    }
    juce::String line = juce::String("[") + juce::String(percent).paddedLeft(' ', 3) + "%] " +
                        juce::String::fromUTF8(message.c_str());
    if (line.length() > kMaxWidth) line = line.substring(0, kMaxWidth - 3) + "...";
    const int width = line.length();
    std::string text = "\r" + line.toStdString();
    if (width < shownWidth_) text += std::string(static_cast<std::size_t>(shownWidth_ - width), ' ');
    write(text);
    shownWidth_ = width;
  }

  static void write(const std::string& text) {
    std::fwrite(text.data(), 1, text.size(), stderr);
    std::fflush(stderr);
  }

  bool terminal_;
  bool enabled_;
  int shownWidth_ = 0;  // characters of the status line now on screen
  bool printedAny_ = false;
  std::chrono::steady_clock::time_point lastPrinted_;
};

int exitCodeFor(const CommandError& error) {
  if (error.code == errc::usage) return kExitUsage;
  if (error.code == errc::connection) return kExitHostUnreachable;
  return kExitCommandFailed;
}

int reportError(const CommandError& error) {
  const std::string line = json{{"error", error.toJson()}}.dump(-1, ' ', false, json::error_handler_t::replace) + "\n";
  std::fwrite(line.data(), 1, line.size(), stderr);
  std::fflush(stderr);
  return exitCodeFor(error);
}

// ---------------------------------------------------------------------------
// Arguments
// ---------------------------------------------------------------------------

[[noreturn]] void usageError(const std::string& message, const std::string& hint = "Run 'maxdaw --help'.") {
  throw CommandError(errc::usage, message, hint);
}

// Pulls the client's own options out of the argument list, wherever they are.
// What remains is the command and its params.
std::vector<std::string> extractGlobalOptions(const std::vector<std::string>& args, GlobalOptions& options,
                                              bool& wantsVersion, bool& wantsHelp) {
  std::vector<std::string> rest;
  std::string instance;
  std::string kind;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string& arg = args[i];
    const auto valueOf = [&](const std::string& flag, std::string& out) {
      if (arg == flag) {
        if (i + 1 >= args.size()) usageError(flag + " needs a value");
        out = args[++i];
        return true;
      }
      if (arg.rfind(flag + "=", 0) == 0) {
        out = arg.substr(flag.size() + 1);
        return true;
      }
      return false;
    };
    std::string value;
    if (valueOf("--instance", value)) {
      instance = value;
    } else if (valueOf("--timeout", value)) {
      double seconds = 0.0;
      const char* end = value.data() + value.size();
      const auto parsed = std::from_chars(value.data(), end, seconds);
      if (parsed.ec != std::errc() || parsed.ptr != end || !std::isfinite(seconds) || seconds < 0.001 ||
          seconds > kMaxTimeoutSeconds)
        usageError("--timeout needs a number of seconds from 0.001 to 86400, got '" + value + "'",
                   "Example: --timeout 30. Leave it out to wait as long as the command runs.");
      options.timeoutMs = std::max(1, static_cast<int>(std::lround(seconds * 1000.0)));
    } else if (valueOf("--author", value)) {
      options.host.clientName = juce::String::fromUTF8(value.c_str()).trim().toStdString();
      if (options.host.clientName.empty()) usageError("--author needs a name");
    } else if (valueOf("--as", value)) {
      if (value != "agent" && value != "human") usageError("--as is 'agent' or 'human', got '" + value + "'");
      kind = value;
    } else if (arg == "--pretty") {
      options.pretty = true;
    } else if (arg == "--text") {
      options.text = true;
    } else if (arg == "--no-autostart" || arg == "--noAutostart") {
      options.host.autoStart = false;
    } else if (arg == "--progress") {
      options.progress = true;
    } else if (arg == "--version" && rest.empty()) {
      wantsVersion = true;
    } else if ((arg == "--help" || arg == "-h") && rest.empty()) {
      wantsHelp = true;
    } else {
      rest.push_back(arg);
    }
  }
  options.host.instance = resolveInstanceName(instance);
  if (!isValidInstanceName(options.host.instance))
    usageError("Invalid instance name '" + options.host.instance + "'", "Use 1-64 characters from A-Z a-z 0-9 _ - .");
  if (options.host.clientName.empty())
    options.host.clientName = juce::String::fromUTF8(environmentVariable("MAXDAW_AUTHOR").c_str()).trim().toStdString();
  if (kind.empty()) kind = environmentVariable("MAXDAW_AUTHOR_KIND");
  if (!kind.empty() && kind != "agent" && kind != "human")
    usageError("MAXDAW_AUTHOR_KIND is 'agent' or 'human', got '" + kind + "'");
  options.host.clientKind = kind.empty() ? "agent" : kind;
  return rest;
}

std::string readAllStdin() {
#if defined(_WIN32)
  _setmode(_fileno(stdin), _O_BINARY);
#endif
  std::ostringstream buffer;
  buffer << std::cin.rdbuf();
  return buffer.str();
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

// Fetches (and caches) a command's params schema from the host, so flags are
// typed by the same schema the host validates against.
class SchemaCache {
 public:
  explicit SchemaCache(RpcClient& client) : client_(client) {}

  const json& paramsSchema(const std::string& command) {
    const auto cached = cache_.find(command);
    if (cached != cache_.end()) return cached->second;
    json schema = json::object();
    try {
      const json spec = client_.call("help", json{{"topic", command}});
      // A group name answers with a listing instead of a spec; leave the schema
      // empty and let the host report the unknown command.
      if (spec.is_object() && spec.value("name", "") == command && spec.contains("params")) schema = spec["params"];
    } catch (const CommandError& e) {
      if (e.code == errc::connection) throw;
    }
    return cache_.emplace(command, std::move(schema)).first->second;
  }

 private:
  RpcClient& client_;
  std::map<std::string, json> cache_;
};

// The host has its own working directory, so relative paths are made absolute
// here, against ours, before they are sent (params the schema marks format=path).
json withAbsolutePaths(const json& paramsSchema, json params) {
  std::error_code ec;
  const std::filesystem::path here = std::filesystem::current_path(ec);
  if (ec) return params;
  return schema::absolutizePaths(paramsSchema, std::move(params), here);
}

int runCommand(std::string command, std::vector<std::string> args, const GlobalOptions& options) {
  // `maxdaw help track` — the one positional argument the CLI accepts.
  if (command == "help" && !args.empty() && args.front().rfind("--", 0) != 0) {
    const std::string topic = args.front();
    args.erase(args.begin());
    args.insert(args.begin(), {"--topic", topic});
  }
  // `maxdaw help clip.write --text`: the compact text form instead of JSON Schema.
  if (command == "help" && options.text && std::find(args.begin(), args.end(), "--markdown") == args.end() &&
      std::find(args.begin(), args.end(), "--format") == args.end())
    args.insert(args.end(), {"--format", "text"});

  RpcClient client;
  identify(client, options);
  connectToHost(client, options.host);
  SchemaCache schemas(client);
  // `maxdaw project open --dir ...` is `maxdaw project.open --dir ...`: a group name
  // followed by a bare word. Some names are both (`render`, `render status`); no command
  // takes a bare word itself, so there the longer name wins when it exists.
  if (command.find('.') == std::string::npos && command != "help" && !args.empty() && !args.front().empty() &&
      args.front().rfind("-", 0) != 0) {
    const std::string joined = command + "." + args.front();
    if (schemas.paramsSchema(command).empty() || !schemas.paramsSchema(joined).empty()) {
      command = joined;
      args.erase(args.begin());
    }
  }
  // `maxdaw track.add --help` == `maxdaw help track.add`, unless "--help" is the
  // value of a param (`--text --help`).
  if (requestsHelp(schemas.paramsSchema(command), args)) {
    std::vector<std::string> helpArgs = {"--topic", command};
    if (options.text) helpArgs.insert(helpArgs.end(), {"--format", "text"});
    command = "help";
    args = std::move(helpArgs);
  }
  json params = json::object();
  if (!args.empty()) {
    const json& paramsSchema = schemas.paramsSchema(command);
    params = withAbsolutePaths(paramsSchema, parseFlagArgs(paramsSchema, args, command));
  }
  json result;
  {
    ProgressPrinter progress(options);
    result = client.call(command, params, options.timeoutMs, progress.handler());
  }
  printResult(result, options);
  return kExitOk;
}

// `maxdaw live` opens the window; `maxdaw live say ...` is `maxdaw live.say ...`. False when
// it is none of the live commands, or their help is asked for: the host has that.
bool runLive(std::string command, std::vector<std::string> args, const GlobalOptions& options) {
  if (command == "live") {
    if (args.empty()) {
      command = "live.show";
    } else {
      command += "." + args.front();
      args.erase(args.begin());
    }
  }
  if (!isLiveCommand(command)) return false;
  const json paramsSchema = liveCommandSchema(command);
  if (requestsHelp(paramsSchema, args)) return false;
  printResult(runLiveCommand(command, args.empty() ? json::object() : parseFlagArgs(paramsSchema, args, command), options.host), options);
  return true;
}

int runBatch(const std::vector<std::string>& args, const GlobalOptions& options) {
  std::string file;
  bool atomic = true;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i] == "--no-atomic") {
      atomic = false;
    } else if (args[i] == "--atomic") {
      atomic = true;
    } else if (args[i] == "--file") {
      if (i + 1 >= args.size()) usageError("--file needs a path");
      file = args[++i];
    } else if (args[i].rfind("--file=", 0) == 0) {
      file = args[i].substr(7);
    } else {
      usageError("Unexpected argument '" + args[i] + "' for batch", "Usage: maxdaw batch [--file cmds.jsonl] [--no-atomic]");
    }
  }

  std::string input = file.empty() || file == "-" ? readAllStdin() : files::readText(files::fromUtf8(file));
  if (input.rfind("\xEF\xBB\xBF", 0) == 0) input.erase(0, 3);  // UTF-8 BOM

  RpcClient client;
  identify(client, options);
  connectToHost(client, options.host);
  SchemaCache schemas(client);

  json commands = json::array();
  std::istringstream lines(input);
  std::string line;
  int lineNumber = 0;
  while (std::getline(lines, line)) {
    ++lineNumber;
    const auto first = line.find_first_not_of(" \t\r");
    if (first == std::string::npos || line[first] == '#') continue;
    const std::string where = "batch line " + std::to_string(lineNumber);
    if (line[first] == '{') {
      json entry = json::parse(line, nullptr, /*allow_exceptions=*/false);
      if (entry.is_discarded() || !entry.is_object())
        usageError(where + " is not a valid JSON object", R"(Example: {"cmd":"track.add","params":{"name":"Bass"}})");
      if (entry.contains("cmd") && entry["cmd"].is_string() && entry.contains("params") && entry["params"].is_object())
        entry["params"] = withAbsolutePaths(schemas.paramsSchema(entry["cmd"].get<std::string>()), entry["params"]);
      commands.push_back(std::move(entry));
      continue;
    }
    try {
      std::vector<std::string> tokens = splitCommandLine(line);
      if (tokens.empty()) continue;
      const std::string command = tokens.front();
      tokens.erase(tokens.begin());
      const json& paramsSchema = schemas.paramsSchema(command);
      commands.push_back(
          json{{"cmd", command}, {"params", withAbsolutePaths(paramsSchema, parseFlagArgs(paramsSchema, tokens, command))}});
    } catch (const CommandError& e) {
      if (e.code != errc::usage) throw;
      throw CommandError(errc::usage, where + ": " + e.what(), e.hint);
    }
  }

  json results;
  {
    ProgressPrinter progress(options);
    results = client.call("batch", json{{"commands", commands}, {"atomic", atomic}}, options.timeoutMs, progress.handler());
  }
  printResult(results, options);
  for (const auto& result : results)
    if (result.is_object() && result.contains("error")) return kExitCommandFailed;
  return kExitOk;
}

int runOpen(const std::vector<std::string>& args, const GlobalOptions& options) {
  constexpr const char* usage = "Usage: maxdaw open <folder|project.json>";
  if (args.empty()) usageError("open needs a project folder", usage);
  if (args.size() > 1 || args.front().rfind("--", 0) == 0)
    usageError("Unexpected argument '" + (args.size() > 1 ? args[1] : args.front()) + "' for open", usage);

  std::error_code ec;
  const std::filesystem::path given = std::filesystem::absolute(files::fromUtf8(args.front()), ec).lexically_normal();
  // "Song/" and "Song/project.json" are the folder "Song".
  const std::filesystem::path directory =
      given.filename() == kProjectFileName || !given.has_filename() ? given.parent_path() : given;
  if (!std::filesystem::is_regular_file(directory / kProjectFileName, ec))
    throw CommandError(errc::notFound, "No project at " + files::toUtf8(directory),
                       "A project is a directory containing project.json. Create one with project.new --dir <path>.");
  if (!options.host.autoStart && instancesWithProject(directory, instancesDirectory()).empty())
    throw CommandError(errc::connection, "No running host has " + files::toUtf8(directory) + " open",
                       "Leave out --no-autostart to start one.");

  const json shown = openForHuman(options.host, directory, options.timeoutMs > 0 ? options.timeoutMs : kOpenTimeoutMs);
  printResult(json{{"instance", shown.at("instance")},
                   {"pid", shown.at("pid")},
                   {"project", files::toUtf8(directory)},
                   {"window", true},
                   {"started", shown.at("started")}},
              options);
  return kExitOk;
}

int runHost(const std::vector<std::string>& args, GlobalOptions options) {
  constexpr const char* usage =
      "Usage: maxdaw host start [--gui] [--project <dir>] | stop [--save|--discard] | status | list";
  if (args.empty()) usageError("host needs an action", usage);
  const std::string action = args.front();
  bool save = false;
  bool discard = false;
  bool overwrite = false;
  for (std::size_t i = 1; i < args.size(); ++i) {
    if (args[i] == "--gui" && action == "start") {
      options.host.gui = true;
    } else if (args[i] == "--headless" && action == "start") {
      options.host.gui = false;
    } else if (args[i] == "--project" && action == "start") {
      if (i + 1 >= args.size()) usageError("--project needs a directory");
      options.host.projectDir = args[++i];
    } else if (args[i].rfind("--project=", 0) == 0 && action == "start") {
      options.host.projectDir = args[i].substr(10);
    } else if (args[i] == "--save" && action == "stop") {
      save = true;
    } else if (args[i] == "--discard" && action == "stop") {
      discard = true;
    } else if (args[i] == "--overwrite" && action == "stop") {
      overwrite = true;
    } else {
      usageError("Unexpected argument '" + args[i] + "' for host " + action, usage);
    }
  }
  const std::string& instance = options.host.instance;
  RpcClient client;
  identify(client, options);

  if (action == "start") {
    if (const auto running = connectToRunningHost(client, instance)) {
      if (!options.host.projectDir.empty())
        throw CommandError(errc::state, "Instance '" + instance + "' is already running, so --project was not applied",
                           "Open the project with 'maxdaw project.open --dir <dir>'.");
      json result = {{"instance", instance}, {"running", true}, {"started", false}, {"pid", running->pid}, {"port", running->port}};
      // An agent's headless host is already up: --gui opens the window on it.
      if (options.host.gui)
        result["window"] = client.call("host.showWindow", json::object(), kShowWindowTimeoutMs).value("window", false);
      printResult(result, options);
      return kExitOk;
    }
    const InstanceInfo info = startHost(options.host);
    json result = {{"instance", instance}, {"running", true}, {"started", true}, {"pid", info.pid}, {"port", info.port}, {"headless", !options.host.gui}};
    if (options.host.gui) result["window"] = true;
    printResult(result, options);
    return kExitOk;
  }

  if (action == "stop") {
    const auto running = connectToRunningHost(client, instance);
    if (!running) {
      printResult(json{{"instance", instance}, {"running", false}, {"stopped", false}}, options);
      return kExitOk;
    }
    json quit = {{"save", save}, {"discard", discard}};
    if (overwrite) quit["overwrite"] = true;  // hosts up to 0.3.0 do not know it
    const json reply = client.call("host.quit", quit, 10000);
    client.close();
    if (!waitForExit(running->pid, 15000))
      throw CommandError(errc::state, "The host (pid " + std::to_string(running->pid) + ") did not exit within 15 s",
                         "It may be busy; end the process manually if it stays.");
    json result = {{"instance", instance}, {"running", false}, {"stopped", true}, {"pid", running->pid}};
    if (reply.is_object() && reply.value("discardedUnsavedChanges", false)) result["discardedUnsavedChanges"] = true;
    printResult(result, options);
    return kExitOk;
  }

  if (action == "status") {
    if (!connectToRunningHost(client, instance)) {
      printResult(json{{"instance", instance}, {"running", false}}, options);
      return kExitOk;
    }
    json status = client.call("host.status", json::object(), 10000);
    status["running"] = true;
    printResult(status, options);
    return kExitOk;
  }

  if (action == "list") {
    printResult(describeInstances(instancesDirectory()), options);
    return kExitOk;
  }

  usageError("Unknown host action '" + action + "'", usage);
}

int run(const std::vector<std::string>& rawArgs) {
  GlobalOptions options;
  bool wantsVersion = false;
  bool wantsHelp = false;
  std::vector<std::string> args = extractGlobalOptions(rawArgs, options, wantsVersion, wantsHelp);

  if (wantsHelp) {
    writeStdout(kUsage);
    return kExitOk;
  }
  if (wantsVersion) {
    printResult(json{{"version", kVersion}}, options);
    return kExitOk;
  }
  if (args.empty()) usageError("No command given", "Run 'maxdaw --help' for usage or 'maxdaw help' to list commands.");

  const std::string command = args.front();
  args.erase(args.begin());
  if (command.rfind("--", 0) == 0) usageError("Unknown option '" + command + "'");

  // The client's own commands answer --help themselves, without a host. Commands of
  // the host get theirs from it (runCommand), since the host owns the command list.
  const auto wantsLocalHelp = [&](std::initializer_list<const char*> valueFlags) {
    for (std::size_t i = 0; i < args.size(); ++i) {
      if (args[i] == "--help" || args[i] == "-h") return true;
      if (std::any_of(valueFlags.begin(), valueFlags.end(), [&](const char* flag) { return args[i] == flag; })) ++i;
    }
    return false;
  };
  const char* localUsage = nullptr;
  if (command == "host" && wantsLocalHelp({"--project"})) localUsage = kHostUsage;
  if (command == "open" && wantsLocalHelp({})) localUsage = kOpenUsage;
  if (command == "batch" && wantsLocalHelp({"--file"})) localUsage = kBatchUsage;
  if (command == "mcp" && wantsLocalHelp({})) localUsage = kMcpUsage;
  if (localUsage != nullptr) {
    writeStdout(localUsage);
    return kExitOk;
  }

  if (command == "mcp") return runMcpServer(options.host);
  if (command == "host") return runHost(args, options);
  if (command == "open") return runOpen(args, options);
  if (command == "batch") return runBatch(args, options);
  if (runLive(command, args, options)) return kExitOk;
  return runCommand(command, std::move(args), options);
}

int runGuarded(const std::vector<std::string>& args) {
  try {
    return run(args);
  } catch (const CommandError& e) {
    return reportError(e);
  } catch (const std::exception& e) {
    return reportError(CommandError(errc::internal, std::string("maxdaw failed unexpectedly: ") + e.what()));
  }
}

}  // namespace

}  // namespace maxdaw

#if defined(_WIN32)

// wmain: argv arrives as UTF-16, so names with accents survive whatever the
// console code page is. Output is UTF-8 bytes with no CRLF translation.
int wmain(int argc, wchar_t* argv[]) {
  _setmode(_fileno(stdout), _O_BINARY);
  _setmode(_fileno(stderr), _O_BINARY);
  const UINT previousCodePage = GetConsoleOutputCP();
  SetConsoleOutputCP(CP_UTF8);

  std::vector<std::string> args;
  for (int i = 1; i < argc; ++i) args.push_back(juce::String(argv[i]).toStdString());
  const int exitCode = maxdaw::runGuarded(args);

  if (previousCodePage != 0) SetConsoleOutputCP(previousCodePage);
  return exitCode;
}

#else

int main(int argc, char* argv[]) {
  std::vector<std::string> args(argv + (argc > 0 ? 1 : 0), argv + argc);
  return maxdaw::runGuarded(args);
}

#endif
