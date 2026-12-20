#include "core/rpc/SocketIo.h"

#include <algorithm>

#include <juce_core/juce_core.h>

namespace maxdaw::rpc {

bool sendAll(juce::StreamingSocket& socket, std::string_view data, int stallTimeoutMs) {
  constexpr int kPollMs = 100;
  constexpr std::size_t kMaxChunk = 1u << 20;
  std::size_t sent = 0;
  int stalledMs = 0;
  while (sent < data.size()) {
    const int ready = socket.waitUntilReady(false, kPollMs);
    if (ready < 0) return false;
    if (ready == 0) {
      stalledMs += kPollMs;
      if (stalledMs >= stallTimeoutMs) return false;
      continue;
    }
    const int written = socket.write(data.data() + sent, static_cast<int>(std::min(data.size() - sent, kMaxChunk)));
    if (written < 0) return false;
    if (written > 0) stalledMs = 0;
    sent += static_cast<std::size_t>(written);
  }
  return true;
}

}  // namespace maxdaw::rpc
