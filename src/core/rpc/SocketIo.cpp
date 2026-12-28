#include "core/rpc/SocketIo.h"

#include <algorithm>

#if defined(_WIN32)
#include <winsock2.h>
#else
#include <sys/socket.h>
#endif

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

bool peerClosed(juce::StreamingSocket& socket) {
  const int ready = socket.waitUntilReady(true, 0);
  if (ready <= 0) return ready < 0;
  char next = 0;
#if defined(_WIN32)
  return ::recv(static_cast<SOCKET>(socket.getRawSocketHandle()), &next, 1, MSG_PEEK) == 0;
#else
  return ::recv(socket.getRawSocketHandle(), &next, 1, MSG_PEEK) == 0;
#endif
}

}  // namespace maxdaw::rpc
