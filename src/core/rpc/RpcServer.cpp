#include "core/rpc/RpcServer.h"

#include <algorithm>
#include <atomic>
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

bool sendLine(juce::StreamingSocket& socket, std::string line) {
  line += '\n';
  return rpc::sendAll(socket, line);
}

// Identity of the client served by this connection thread (set by "auth").
thread_local CallerInfo connectionCaller;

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

      auto connection = std::make_unique<Connection>();
      connection->socket = std::move(socket);
      Connection* raw = connection.get();
      const std::lock_guard<std::mutex> lock(connectionsMutex);
      connection->thread = std::thread([this, raw] {
        serve(*raw->socket);
        raw->finished = true;
      });
      connections.push_back(std::move(connection));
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
    std::string buffer;
    std::size_t scanned = 0;
    std::vector<char> chunk(kReadChunk);
    bool authenticated = false;

    while (!stopping) {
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
        const std::string response = handleLine(line, authenticated, keepOpen);
        if (!response.empty() && !sendLine(socket, response)) keepOpen = false;
        if (!keepOpen) {
          socket.close();
          return;
        }
      }
      if (buffer.size() > kMaxMessageBytes) break;
    }
    socket.close();
  }

  // Returns the response line ("" for notifications). Clears `keepOpen` when the
  // connection must be dropped (failed auth).
  std::string handleLine(const std::string& line, bool& authenticated, bool& keepOpen) {
    const json request = json::parse(line, nullptr, /*allow_exceptions=*/false);
    if (request.is_discarded())
      return rpc::encode(rpc::makeError(nullptr, rpc::kParseError,
                                        CommandError(errc::invalid, "Request is not valid JSON",
                                                     "Send one JSON-RPC 2.0 object per line.")));

    const json id = request.is_object() && request.contains("id") ? request["id"] : json(nullptr);
    const bool isNotification = !request.is_object() || !request.contains("id");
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
