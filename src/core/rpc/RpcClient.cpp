#include "core/rpc/RpcClient.h"

#include <algorithm>
#include <chrono>
#include <vector>

#include <juce_core/juce_core.h>

#include "core/rpc/Protocol.h"
#include "core/rpc/SocketIo.h"

namespace maxdaw {

namespace {
constexpr int kPollMs = 100;
constexpr std::size_t kReadChunk = 64 * 1024;
}  // namespace

struct RpcClient::Impl {
  juce::StreamingSocket socket;
  std::string buffer;
  std::size_t scanned = 0;
  long long nextId = 1;
  std::string identityName;
  std::string identityKind = "agent";
  std::function<void(const json&)> humanMessage;
  std::function<bool()> unwanted;
  bool refused = false;

  void reset() {
    socket.close();
    buffer.clear();
    scanned = 0;
  }

  [[noreturn]] void drop(const std::string& message) {
    reset();
    throw CommandError(errc::connection, message, "Check 'maxdaw host status'; 'maxdaw host start' starts a host.");
  }

  void send(const json& message) {
    std::string line = rpc::encode(message);
    line += '\n';
    if (!rpc::sendAll(socket, line)) drop("Lost the connection to the host while sending");
  }

  using Clock = std::chrono::steady_clock;

  // Next complete line from the host; `timeoutMs` > 0 gives up at `deadline`.
  std::string readLine(int timeoutMs, Clock::time_point deadline) {
    std::vector<char> chunk(kReadChunk);
    for (;;) {
      const auto newline = buffer.find('\n', scanned);
      if (newline != std::string::npos) {
        std::string line = buffer.substr(0, newline);
        buffer.erase(0, newline + 1);
        scanned = 0;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return line;
      }
      scanned = buffer.size();
      if (unwanted && unwanted()) drop("The answer is not wanted any more");

      int wait = kPollMs;
      if (timeoutMs > 0) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (remaining <= 0) {
          // The reply to the abandoned request would arrive later and be mistaken
          // for the next one's: the connection cannot be reused.
          reset();
          throw CommandError(errc::timeout,
                             "No answer from the host within " + std::to_string(timeoutMs) + " ms; gave up waiting",
                             "The host may still finish the command: check its state before retrying, or allow "
                             "more time (--timeout).");
        }
        wait = static_cast<int>(std::min<long long>(remaining, kPollMs));
      }
      const int ready = socket.waitUntilReady(true, wait);
      if (ready < 0) drop("Lost the connection to the host");
      if (ready == 0) continue;
      const int received = socket.read(chunk.data(), static_cast<int>(chunk.size()), false);
      if (received <= 0) drop("The host closed the connection");
      buffer.append(chunk.data(), static_cast<std::size_t>(received));
    }
  }
};

RpcClient::RpcClient() : impl_(std::make_unique<Impl>()) {}
RpcClient::~RpcClient() { close(); }

bool RpcClient::isConnected() const { return impl_->socket.isConnected(); }

void RpcClient::close() { impl_->reset(); }

bool RpcClient::connectRefused() const { return impl_->refused; }

void RpcClient::connect(int port, const std::string& token, int timeoutMs, int authTimeoutMs) {
  close();
  impl_->refused = false;
  if (!impl_->socket.connect("127.0.0.1", port, timeoutMs)) {
    impl_->refused = true;
    throw CommandError(errc::connection, "No MaxDaw host is listening on 127.0.0.1:" + std::to_string(port),
                       "Start one with 'maxdaw host start'.");
  }
  json auth = {{"token", token}};
  if (!impl_->identityName.empty()) auth["client"] = json{{"name", impl_->identityName}, {"kind", impl_->identityKind}};
  try {
    call(rpc::kAuthMethod, auth, authTimeoutMs > 0 ? authTimeoutMs : timeoutMs);
  } catch (...) {
    close();
    throw;
  }
}

void RpcClient::setIdentity(std::string name, std::string kind) {
  impl_->identityName = std::move(name);
  impl_->identityKind = std::move(kind);
}

void RpcClient::onHumanMessage(std::function<void(const json&)> handler) { impl_->humanMessage = std::move(handler); }

void RpcClient::giveUpWhen(std::function<bool()> unwanted) { impl_->unwanted = std::move(unwanted); }

json RpcClient::call(const std::string& method, const json& params, int timeoutMs, const ProgressHandler& onProgress) {
  if (!impl_->socket.isConnected())
    throw CommandError(errc::connection, "Not connected to a MaxDaw host", "Start one with 'maxdaw host start'.");

  const long long id = impl_->nextId++;
  const auto deadline = Impl::Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
  impl_->send(rpc::makeRequest(id, method, params));

  for (;;) {
    const std::string line = impl_->readLine(timeoutMs, deadline);
    if (line.empty()) continue;
    const json response = json::parse(line, nullptr, /*allow_exceptions=*/false);
    if (response.is_discarded() || !response.is_object()) impl_->drop("The host sent a malformed response");
    if (!response.contains("id") && response.contains("method")) {
      // A notification from the host. One of a kind this client does not know is skipped.
      const auto progress = response.find("params");
      if (impl_->humanMessage && response["method"] == rpc::kHumanMethod && progress != response.end() && progress->is_object()) {
        try {
          impl_->humanMessage(*progress);
        } catch (const std::exception&) {
          // It comes again with a later command; the result must not be lost.
        }
      }
      if (onProgress && response["method"] == rpc::kProgressMethod && progress != response.end() &&
          progress->is_object() && progress->contains("id") && (*progress)["id"] == json(id)) {
        const auto fraction = progress->find("fraction");
        const auto message = progress->find("message");
        try {
          onProgress(fraction != progress->end() && fraction->is_number() ? fraction->get<double>() : 0.0,
                     message != progress->end() && message->is_string() ? message->get<std::string>() : std::string());
        } catch (const std::exception&) {
          // A display problem must not lose the result.
        }
      }
      continue;
    }
    // An error without a usable id (parse error, failed auth) still answers us.
    const bool idMatches = response.contains("id") && response["id"] == json(id);
    const bool anonymousError = response.contains("error") && (!response.contains("id") || response["id"].is_null());
    if (!idMatches && !anonymousError) continue;
    if (response.contains("error")) throw rpc::errorFromJson(response["error"]);
    if (!response.contains("result")) impl_->drop("The host sent a response without a result");
    return response["result"];
  }
}

}  // namespace maxdaw
