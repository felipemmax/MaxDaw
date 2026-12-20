#pragma once

#include <functional>
#include <memory>
#include <string>

#include "core/commands/CommandRegistry.h"
#include "core/session/Session.h"

namespace maxdaw {

// JSON-RPC server on 127.0.0.1 (see Protocol.h). One thread accepts, one thread
// per connection reads lines, authenticates and calls the handler. The server
// knows nothing about commands or threads: the handler decides where work runs.
class RpcServer {
 public:
  // Called on a connection thread for each authenticated request; several
  // connections may call it at once. Returns the result or throws CommandError.
  using Handler = std::function<json(const std::string& method, const json& params)>;

  RpcServer(std::string token, Handler handler);
  ~RpcServer();  // calls stop()
  RpcServer(const RpcServer&) = delete;
  RpcServer& operator=(const RpcServer&) = delete;

  // Listens on `port` (0 = let the OS pick). Throws CommandError E_IO on failure.
  void start(int port = 0);
  // Stops accepting, lets requests in flight finish, closes every connection and
  // joins all threads. If handlers block on another thread (see
  // MessageThreadDispatcher) release them before calling this from that thread.
  void stop();

  bool isRunning() const;
  int port() const;  // the bound port, 0 when not running

  // 128 random bits as hex, for the discovery file.
  static std::string generateToken();

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// The standard handler: runs `method` through the registry. Commands whose spec
// says CommandThread::Worker run on the calling (connection) thread; everything
// else is handed to `dispatch`, which must run the job on the session's thread and
// return when it is done. A null `dispatch` runs everything inline (single-threaded
// tests). "batch" is an ordinary registry command, so it needs no special casing.
RpcServer::Handler makeCommandHandler(const CommandRegistry& registry, CommandContext& context,
                                      Session::MainThreadDispatcher dispatch);

}  // namespace maxdaw
