#pragma once

#include <array>
#include <atomic>
#include <cstddef>

namespace maxdaw {

// Fixed-capacity single-producer / single-consumer queue of trivially copyable
// items. push and pop never lock, allocate or wait, so either end may be the audio
// thread. One slot stays empty: the usable capacity is N - 1.
template <typename T, std::size_t N>
class SpscQueue {
 public:
  // False when the queue is full (the item is dropped).
  bool push(const T& item) {
    const std::size_t write = write_.load(std::memory_order_relaxed);
    const std::size_t next = (write + 1) % N;
    if (next == read_.load(std::memory_order_acquire)) return false;
    items_[write] = item;
    write_.store(next, std::memory_order_release);
    return true;
  }

  bool pop(T& item) {
    const std::size_t read = read_.load(std::memory_order_relaxed);
    if (read == write_.load(std::memory_order_acquire)) return false;
    item = items_[read];
    read_.store((read + 1) % N, std::memory_order_release);
    return true;
  }

  // Next item without removing it; consumer side only.
  const T* peek() const {
    const std::size_t read = read_.load(std::memory_order_relaxed);
    if (read == write_.load(std::memory_order_acquire)) return nullptr;
    return &items_[read];
  }

 private:
  std::array<T, N> items_{};
  std::atomic<std::size_t> write_{0};
  std::atomic<std::size_t> read_{0};
};

}  // namespace maxdaw
