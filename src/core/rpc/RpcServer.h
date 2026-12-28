#pragma once

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

#include "core/commands/CommandRegistry.h"
#include "core/session/Session.h"

namespace maxdaw {

// JSON-RPC server on 127.0.0.1 (see Protocol.h). One thread accepts, one thread
// per connection reads lines, authenticates and calls the handler. The server
// knows nothing about commands or threads: the handler decides where work runs.
//
// Progress: while the handler runs a request that has an id, currentRpcProgress()
// (below) gives a sink that sends "progress" notifications for it on the same
// connection, before the response. Clients that do not look at them still work.
//
// Hardening (any local process can connect, the token is the only gate): before auth
// a connection may send only a short line and must authenticate within a deadline;
// the number of connections is capped; a request nested deeper than a few dozen levels
// is refused before it is parsed, and an id that is not a string, number or null is
// never echoed (JSON-RPC 2.0 allows nothing else), so no request can make the server
// recurse deeply. A connection whose thread runs out of resources is dropped alone.
class RpcServer {
 public:
  // Called on a connection thread for each authenticated request; several
  // connections may call it at once. Returns the result or throws CommandError.
  using Handler = std::function<json(const std::string& method, const json& params)>;

  struct Limits {
    std::size_t maxUnauthenticatedBytes = 64 * 1024;  // a longer line before auth closes the connection
    std::chrono::milliseconds authTimeout{10000};       // not authenticated by then: closed
    int maxConnections = 128;                           // a connection beyond this is closed at once
    int maxNestingDepth = 64;                           // deeper requests: Invalid Request, id null
  };

  RpcServer(std::string token, Handler handler);
  // Before start().
  void setLimits(const Limits& limits);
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
//
// Each call runs on a copy of `context` whose caller is the identity the connection
// sent with "auth": {"token", "client": {"name": "claude-code", "kind": "agent"}}.
// A client that sends none is {agent, "agent"}. `context`'s own caller (the GUI's
// human) is never used for RPC calls. The copy's progress sink is
// currentRpcProgress(), so CommandContext::progress reaches the caller.
RpcServer::Handler makeCommandHandler(const CommandRegistry& registry, CommandContext& context,
                                      Session::MainThreadDispatcher dispatch);

// The identity the client of the connection served by the calling thread sent with
// "auth"; {agent, "agent"} when it sent none or the thread serves no connection.
CallerInfo currentRpcCaller();

// A sink that reports progress of the request the calling connection thread is
// handling, as {"method":"progress","params":{"id","fraction","message"}} on its
// connection. Empty when the thread handles no request, or the request is a
// notification (no id: nobody to tell). The sink may be copied to and called from
// any thread while the request runs; it sends at most one notification per 100 ms
// (the first, and one that reaches fraction 1, always go), never blocks for long on
// a client that does not read, and does nothing once the response has been sent.
ProgressSink currentRpcProgress();

// Sends another notification with the request the calling connection thread is handling, before
// its response (Protocol.h); `params` is an object and gets the request's "id". False when
// there is nobody to tell.
bool notifyRpcCaller(const std::string& method, json params);
// Whether the client of that request is still there to get its response. Calling connection
// thread only; false outside of a request with an id.
bool rpcCallerListens();

// Reads {"name", "kind"} as sent with "auth" (invalid or missing parts fall back to
// the defaults; names are trimmed and cut to 64 bytes).
CallerInfo callerFromJson(const json& client);

}  // namespace maxdaw
