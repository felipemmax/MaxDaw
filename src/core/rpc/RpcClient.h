#pragma once

#include <functional>
#include <memory>
#include <string>

#include "core/Json.h"

namespace maxdaw {

// Blocking JSON-RPC client for one host connection (see Protocol.h).
// Not thread-safe: one call at a time.
class RpcClient {
 public:
  RpcClient();
  ~RpcClient();
  RpcClient(const RpcClient&) = delete;
  RpcClient& operator=(const RpcClient&) = delete;

  // Connects to 127.0.0.1:<port> and authenticates. Throws CommandError
  // E_CONNECTION when nothing listens there (connectRefused() is then true) or the
  // connection drops during auth, E_UNAUTHORIZED when the token is refused, and
  // E_TIMEOUT when something accepts the connection but does not answer in time.
  // `timeoutMs` bounds the TCP connect (on Windows a port nothing listens on is only
  // noticed when it expires); `authTimeoutMs` the answer to auth (0: timeoutMs too).
  void connect(int port, const std::string& token, int timeoutMs = 3000, int authTimeoutMs = 0);
  // True when the last connect() failed because nothing listened on the port.
  bool connectRefused() const;
  // Who this client is, sent with "auth" on the next connect: comments it writes and
  // undo steps it makes are attributed to `name`. Empty name = send nothing (the host
  // then uses {agent, "agent"}). `kind` is "agent" or "human".
  void setIdentity(std::string name, std::string kind = "agent");
  bool isConnected() const;
  void close();

  // Receives the host's progress notifications for the call in flight (Protocol.h),
  // on the calling thread, in order, before call() returns.
  using ProgressHandler = std::function<void(double fraction, const std::string& message)>;

  // Receives what the human told the agent (rpc::kHumanMethod in Protocol.h: its params), on
  // the calling thread, before call() returns or throws. For all calls from now on.
  void onHumanMessage(std::function<void(const json& notice)> handler);

  // Asked about ten times a second while an answer is waited for, on the calling thread. True:
  // the caller does not want it any more, call() closes the connection and throws E_CONNECTION
  // (the host may still finish the command). For all calls from now on, that of connect() too.
  void giveUpWhen(std::function<bool()> unwanted);

  // Sends one request and waits for its response; `timeoutMs <= 0` waits as long
  // as the connection lives (progress notifications do not extend a timeout). A
  // failed command rethrows the host's CommandError unchanged (code, message,
  // hint). A dropped connection throws E_CONNECTION, a timeout E_TIMEOUT (the host
  // may still finish the command); both close the client. An exception thrown by
  // `onProgress` is ignored.
  json call(const std::string& method, const json& params = json::object(), int timeoutMs = 0,
            const ProgressHandler& onProgress = {});

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace maxdaw
