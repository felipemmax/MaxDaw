#pragma once

#include <string_view>

namespace juce {
class StreamingSocket;
}

namespace maxdaw::rpc {

// Writes all of `data`, however large. Returns false when the peer is gone or has
// not accepted any byte for `stallTimeoutMs`.
//
// Needed because juce::StreamingSocket::read(..., false) leaves the socket in
// non-blocking mode on Windows, after which a plain write() of a large message
// fails as soon as the kernel buffer is full.
bool sendAll(juce::StreamingSocket& socket, std::string_view data, int stallTimeoutMs = 30000);

// The peer has closed the connection, as far as this side can know. Reads nothing.
bool peerClosed(juce::StreamingSocket& socket);

}  // namespace maxdaw::rpc
