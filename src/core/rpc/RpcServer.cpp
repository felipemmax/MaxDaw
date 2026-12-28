#include "core/rpc/RpcServer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <exception>
#include <list>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#include <juce_core/juce_core.h>

#include "core/Version.h"
#include "core/rpc/Protocol.h"
#include "core/rpc/SocketIo.h"

namespace maxdaw {

namespace {

constexpr int kPollMs = 100;
constexpr std::size_t kReadChunk = 64 * 1024;
// A single request larger than this is treated as a protocol error, not buffered.
constexpr std::size_t kMaxMessageBytes = 512u * 1024u * 1024u;
// Progress notifications: at most one per interval, and a client that stops reading
// costs the command at most the stall time once (then its progress is dropped).
constexpr auto kProgressInterval = std::chrono::milliseconds(100);
constexpr int kProgressStallMs = 1000;

// The writing side of one connection. Responses come from the connection thread,
// progress notifications from whichever thread runs the command: one line at a time.
class Channel {
 public:
  explicit Channel(juce::StreamingSocket& socket) : socket_(&socket) {}

  bool send(std::string line, int stallTimeoutMs = 30000) {
    line += '\n';
    const std::lock_guard<std::mutex> lock(mutex_);
    return socket_ != nullptr && rpc::sendAll(*socket_, line, stallTimeoutMs);
  }
  // Connection thread only: nobody else may look at what comes in.
  bool peerListens() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return socket_ != nullptr && !rpc::peerClosed(*socket_);
  }
  // Called before the socket goes away; later sends do nothing.
  void close() {
    const std::lock_guard<std::mutex> lock(mutex_);
    socket_ = nullptr;
  }

 private:
  std::mutex mutex_;
  juce::StreamingSocket* socket_;
};

// The progress of one request (with an id) while it runs.
class RequestProgress {
 public:
  RequestProgress(std::shared_ptr<Channel> channel, json id) : channel_(std::move(channel)), id_(std::move(id)) {}

  void report(double fraction, const std::string& message) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (finished_) return;
    const auto now = std::chrono::steady_clock::now();
    const bool due = !sentAny_ || now - lastSent_ >= kProgressInterval || (fraction >= 1.0 && lastFraction_ < 1.0);
    if (!due) return;
    if (!channel_->send(rpc::encode(rpc::makeProgress(id_, fraction, message)), kProgressStallMs)) {
      finished_ = true;  // the client is gone or not reading: stop trying
      return;
    }
    sentAny_ = true;
    lastSent_ = now;
    lastFraction_ = fraction;
  }

  bool notify(const std::string& method, json params) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !finished_ && channel_->peerListens() && channel_->send(rpc::encode(rpc::makeNotice(id_, method, std::move(params))), kProgressStallMs);
  }

  bool clientListens() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !finished_ && channel_->peerListens();
  }

  // The response is about to be sent: nothing may follow it.
  void finish() {
    const std::lock_guard<std::mutex> lock(mutex_);
    finished_ = true;
  }

 private:
  std::shared_ptr<Channel> channel_;
  json id_;
  std::mutex mutex_;
  bool finished_ = false;
  bool sentAny_ = false;
  double lastFraction_ = 0;
  std::chrono::steady_clock::time_point lastSent_;
};

// Identity of the client served by this connection thread (set by "auth").
thread_local CallerInfo connectionCaller;
// The request this connection thread is handling right now (null: none, or a notification).
thread_local std::shared_ptr<RequestProgress> currentRequest;

// Makes `request` the current one for the handler call, and finishes it afterwards.
class RequestScope {
 public:
  explicit RequestScope(std::shared_ptr<RequestProgress> request) : previous_(std::move(currentRequest)) {
    currentRequest = std::move(request);
  }
  ~RequestScope() {
    if (currentRequest) currentRequest->finish();
    currentRequest = std::move(previous_);
  }
  RequestScope(const RequestScope&) = delete;
  RequestScope& operator=(const RequestScope&) = delete;

 private:
  std::shared_ptr<RequestProgress> previous_;
};

// How deeply arrays and objects nest in `line` (strings skipped), counted without
// parsing, so a hostile line cannot make the parser, a copy or dump() recurse.
int nestingDepth(const std::string& line, int stopAbove) {
  int depth = 0;
  int deepest = 0;
  bool inString = false;
  bool escaped = false;
  for (const char c : line) {
    if (inString) {
      if (escaped)
        escaped = false;
      else if (c == '\\')
        escaped = true;
      else if (c == '"')
        inString = false;
    } else if (c == '"') {
      inString = true;
    } else if (c == '[' || c == '{') {
      deepest = std::max(deepest, ++depth);
      if (deepest > stopAbove) return deepest;
    } else if (c == ']' || c == '}') {
      --depth;
    }
  }
  return deepest;
}

// Constant-time comparison so the token cannot be guessed byte by byte.
bool tokensEqual(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  return diff == 0;
}

}  // namespace

struct RpcServer::Impl {
  struct Connection {
    std::unique_ptr<juce::StreamingSocket> socket;
    std::thread thread;
    std::atomic<bool> finished{false};
  };

  std::string token;
  Handler handler;
  Limits limits;
  juce::StreamingSocket listener;
  std::thread acceptThread;
  std::atomic<bool> running{false};
  std::atomic<bool> stopping{false};
  std::atomic<int> port{0};
  std::mutex connectionsMutex;
  std::list<std::unique_ptr<Connection>> connections;

  void acceptLoop() {
    while (!stopping) {
      const int ready = listener.waitUntilReady(true, kPollMs);
      if (ready < 0) break;
      reapFinished();
      if (ready == 0) continue;
      std::unique_ptr<juce::StreamingSocket> socket(listener.waitForNextConnection());
      if (socket == nullptr) continue;

      const std::lock_guard<std::mutex> lock(connectionsMutex);
      if (static_cast<int>(connections.size()) >= limits.maxConnections) continue;  // closed by the unique_ptr
      try {
        auto connection = std::make_unique<Connection>();
        connection->socket = std::move(socket);
        Connection* raw = connection.get();
        connections.push_back(std::move(connection));
        try {
          raw->thread = std::thread([this, raw] {
            serve(*raw->socket);
            raw->finished = true;
          });
        } catch (const std::exception&) {
          connections.pop_back();  // no thread to be had: this connection is dropped
        }
      } catch (const std::exception&) {
        // Out of memory: this connection is dropped (its socket closes), the server goes on.
      }
    }
  }

  void reapFinished() {
    const std::lock_guard<std::mutex> lock(connectionsMutex);
    for (auto it = connections.begin(); it != connections.end();) {
      if ((*it)->finished) {
        (*it)->thread.join();
        it = connections.erase(it);
      } else {
        ++it;
      }
    }
  }

  void serve(juce::StreamingSocket& socket) {
    const auto channel = std::make_shared<Channel>(socket);
    try {
      serveLines(socket, channel);
    } catch (const std::exception&) {
      // Out of memory (or another resource) on this connection: drop it, keep the host.
    }
    // Progress sinks a command kept beyond its request must not reach a closed socket.
    channel->close();
    socket.close();
  }

  void serveLines(juce::StreamingSocket& socket, const std::shared_ptr<Channel>& channel) {
    std::string buffer;
    std::size_t scanned = 0;
    std::vector<char> chunk(kReadChunk);
    bool authenticated = false;
    const auto authDeadline = std::chrono::steady_clock::now() + limits.authTimeout;

    while (!stopping) {
      if (!authenticated && std::chrono::steady_clock::now() > authDeadline) break;
      const int ready = socket.waitUntilReady(true, kPollMs);
      if (ready < 0) break;
      if (ready == 0) continue;
      const int received = socket.read(chunk.data(), static_cast<int>(chunk.size()), false);
      if (received <= 0) break;  // peer closed
      buffer.append(chunk.data(), static_cast<std::size_t>(received));

      for (;;) {
        const auto newline = buffer.find('\n', scanned);
        if (newline == std::string::npos) {
          scanned = buffer.size();
          break;
        }
        std::string line = buffer.substr(0, newline);
        buffer.erase(0, newline + 1);
        scanned = 0;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        bool keepOpen = true;
        const std::string response = handleLine(line, channel, authenticated, keepOpen);
        if (!response.empty() && !channel->send(response)) keepOpen = false;
        if (!keepOpen) return;
      }
      if (buffer.size() > (authenticated ? kMaxMessageBytes : limits.maxUnauthenticatedBytes)) break;
    }
  }

  // Returns the response line ("" for notifications). Clears `keepOpen` when the
  // connection must be dropped (failed auth).
  std::string handleLine(const std::string& line, const std::shared_ptr<Channel>& channel, bool& authenticated,
                         bool& keepOpen) {
    if (nestingDepth(line, limits.maxNestingDepth) > limits.maxNestingDepth) {
      if (!authenticated) keepOpen = false;
      return rpc::encode(rpc::makeError(
          nullptr, rpc::kInvalidRequest,
          CommandError(errc::invalid, "Request is nested more than " + std::to_string(limits.maxNestingDepth) + " levels deep",
                       "Send flatter params.")));
    }
    const json request = json::parse(line, nullptr, /*allow_exceptions=*/false);
    if (request.is_discarded())
      return rpc::encode(rpc::makeError(nullptr, rpc::kParseError,
                                        CommandError(errc::invalid, "Request is not valid JSON",
                                                     "Send one JSON-RPC 2.0 object per line.")));

    const bool hasId = request.is_object() && request.contains("id");
    if (hasId && !request["id"].is_string() && !request["id"].is_number() && !request["id"].is_null()) {
      if (!authenticated) keepOpen = false;
      return rpc::encode(rpc::makeError(nullptr, rpc::kInvalidRequest,
                                        CommandError(errc::invalid, "Request 'id' must be a string, a number or null",
                                                     R"(Example: {"jsonrpc":"2.0","id":1,"method":"help","params":{}})")));
    }
    const json id = hasId ? request["id"] : json(nullptr);
    const bool isNotification = !hasId;
    if (!request.is_object() || !request.contains("method") || !request["method"].is_string())
      return rpc::encode(rpc::makeError(id, rpc::kInvalidRequest,
                                        CommandError(errc::invalid, "Request needs a string 'method'",
                                                     R"(Example: {"jsonrpc":"2.0","id":1,"method":"help","params":{}})")));

    const std::string method = request["method"].get<std::string>();
    static const json noParams = json::object();
    const json& params = request.contains("params") && !request["params"].is_null() ? request["params"] : noParams;

    if (!authenticated) {
      const bool ok = method == rpc::kAuthMethod && params.is_object() && params.contains("token") &&
                      params["token"].is_string() && tokensEqual(params["token"].get<std::string>(), token);
      if (!ok) {
        keepOpen = false;
        return rpc::encode(rpc::makeError(
            id, rpc::kUnauthorized,
            CommandError(errc::unauthorized, "Authentication required",
                         "The first message must be 'auth' with the token from the instance discovery file.")));
      }
      authenticated = true;
      connectionCaller = callerFromJson(params.value("client", json::object()));
      return isNotification ? std::string() : rpc::encode(rpc::makeResult(id, json{{"ok", true}, {"version", kVersion}}));
    }
    if (method == rpc::kAuthMethod)
      return isNotification ? std::string() : rpc::encode(rpc::makeResult(id, json{{"ok", true}, {"version", kVersion}}));

    const RequestScope scope(isNotification ? nullptr : std::make_shared<RequestProgress>(channel, id));
    try {
      json result = handler(method, params);
      return isNotification ? std::string() : rpc::encode(rpc::makeResult(id, std::move(result)));
    } catch (const CommandError& e) {
      return isNotification ? std::string() : rpc::encode(rpc::makeError(id, rpc::kCommandFailed, e));
    } catch (const std::exception& e) {
      return isNotification ? std::string()
                            : rpc::encode(rpc::makeError(id, rpc::kCommandFailed,
                                                         CommandError(errc::internal, std::string("Unexpected failure: ") + e.what())));
    }
  }
};

RpcServer::RpcServer(std::string token, Handler handler) : impl_(std::make_unique<Impl>()) {
  impl_->token = std::move(token);
  impl_->handler = std::move(handler);
}

RpcServer::~RpcServer() { stop(); }

void RpcServer::setLimits(const Limits& limits) { impl_->limits = limits; }

void RpcServer::start(int port) {
  if (impl_->running) return;
  impl_->stopping = false;
  if (!impl_->listener.createListener(port, "127.0.0.1"))
    throw CommandError(errc::io, "Cannot listen on 127.0.0.1:" + std::to_string(port),
                       "Another process may hold the port; use port 0 to let the OS choose.");
  impl_->port = impl_->listener.getBoundPort();
  impl_->running = true;
  impl_->acceptThread = std::thread([this] { impl_->acceptLoop(); });
}

void RpcServer::stop() {
  if (!impl_->running) return;
  impl_->stopping = true;
  if (impl_->acceptThread.joinable()) impl_->acceptThread.join();
  impl_->listener.close();

  std::list<std::unique_ptr<Impl::Connection>> connections;
  {
    const std::lock_guard<std::mutex> lock(impl_->connectionsMutex);
    connections.swap(impl_->connections);
  }
  for (auto& connection : connections)
    if (connection->thread.joinable()) connection->thread.join();

  impl_->port = 0;
  impl_->running = false;
}

bool RpcServer::isRunning() const { return impl_->running; }
int RpcServer::port() const { return impl_->port; }

std::string RpcServer::generateToken() {
  std::random_device device;
  static constexpr char digits[] = "0123456789abcdef";
  std::string token;
  for (int i = 0; i < 4; ++i) {
    std::uint32_t word = device();
    for (int nibble = 0; nibble < 8; ++nibble, word >>= 4) token += digits[word & 0xF];
  }
  return token;
}

RpcServer::Handler makeCommandHandler(const CommandRegistry& registry, CommandContext& context,
                                      Session::MainThreadDispatcher dispatch) {
  return [&registry, &context, dispatch = std::move(dispatch)](const std::string& method, const json& params) -> json {
    CommandContext callContext(context);
    callContext.setCaller(connectionCaller);
    callContext.setProgressSink(currentRpcProgress());
    const CommandSpec* spec = registry.find(method);
    const bool inlineCall = !dispatch || (spec != nullptr && spec->thread == CommandThread::Worker);
    if (inlineCall) return registry.run(callContext, method, params);

    json result;
    std::exception_ptr failure;
    dispatch([&] {
      try {
        result = registry.run(callContext, method, params);
      } catch (...) {
        failure = std::current_exception();
      }
    });
    if (failure) std::rethrow_exception(failure);
    return result;
  };
}

CallerInfo currentRpcCaller() { return connectionCaller; }

ProgressSink currentRpcProgress() {
  std::shared_ptr<RequestProgress> request = currentRequest;
  if (!request) return {};
  return [request](double fraction, const std::string& message) { request->report(fraction, message); };
}

bool notifyRpcCaller(const std::string& method, json params) {
  const std::shared_ptr<RequestProgress> request = currentRequest;
  return request != nullptr && request->notify(method, std::move(params));
}

bool rpcCallerListens() {
  const std::shared_ptr<RequestProgress> request = currentRequest;
  return request != nullptr && request->clientListens();
}

CallerInfo callerFromJson(const json& client) {
  CallerInfo caller;
  if (!client.is_object()) return caller;
  if (const auto kind = client.find("kind"); kind != client.end() && kind->is_string()) {
    const std::string value = kind->get<std::string>();
    if (value == "human" || value == "agent") caller.kind = value;
  }
  if (const auto name = client.find("name"); name != client.end() && name->is_string()) {
    std::string value = juce::String::fromUTF8(name->get<std::string>().c_str()).trim().substring(0, 64).toStdString();
    if (!value.empty()) caller.name = std::move(value);
  }
  return caller;
}

}  // namespace maxdaw
