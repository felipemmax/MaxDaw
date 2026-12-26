#include "core/rpc/RunningHost.h"

#include "core/commands/CommandError.h"

namespace maxdaw {

namespace {

// A live host on the loopback accepts at once; a port nothing listens on makes us
// wait this long (Windows retries a refused connect) before the file is declared stale.
constexpr int kConnectTimeoutMs = 1500;
// The RPC threads answer auth within milliseconds even when the host is busy; this
// only bounds the wait on a host that took the connection and then hangs.
constexpr int kAuthTimeoutMs = 5000;

}  // namespace

std::optional<InstanceInfo> connectToRunningHost(RpcClient& client, const std::string& instance) {
  const auto info = readInstanceFile(instance, instancesDirectory());
  if (!info) return std::nullopt;
  try {
    client.connect(info->port, info->token, kConnectTimeoutMs, kAuthTimeoutMs);
  } catch (const CommandError& e) {
    // Nothing listens there, or what does is not our host (wrong token), or the
    // process is gone by now: the file outlived its host.
    const bool stale = (e.code == errc::connection && client.connectRefused()) || e.code == errc::unauthorized ||
                       !isSameProcess(info->pid, info->startedAt);
    if (stale) {
      removeInstanceFileIfMatches(*info, instancesDirectory());
      return std::nullopt;
    }
    if (e.code != errc::connection && e.code != errc::timeout) throw;
    // A live host that took the connection but did not answer (stuck, or swamped):
    // its file stays, and no second host is started next to it.
    throw CommandError(errc::connection,
                       "The host of instance '" + instance + "' (pid " + std::to_string(info->pid) +
                           ") is running but not responding: " + e.what(),
                       "Try again in a moment. If it stays like this, end that maxdaw-host process; the next "
                       "command starts a new one.");
  }
  return info;
}

}  // namespace maxdaw
