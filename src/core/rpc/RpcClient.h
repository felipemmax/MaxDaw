#pragma once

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
  // E_CONNECTION when nothing answers, E_UNAUTHORIZED when the token is refused.
  void connect(int port, const std::string& token, int timeoutMs = 3000);
  bool isConnected() const;
  void close();

  // Sends one request and waits for its response; `timeoutMs <= 0` waits as long
  // as the connection lives. A failed command rethrows the host's CommandError
  // unchanged (code, message, hint). A dropped connection or a timeout throws
  // E_CONNECTION and closes the client.
  json call(const std::string& method, const json& params = json::object(), int timeoutMs = 0);

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace maxdaw
