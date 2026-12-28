#include "core/session/CommentFeed.h"

namespace maxdaw {

std::uint64_t CommentFeed::revision() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return revision_;
}

std::uint64_t CommentFeed::publish(CommentEvent event) {
  std::uint64_t assigned = 0;
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    assigned = ++revision_;
    event.revision = assigned;
    events_.push_back(std::move(event));
    while (events_.size() > kMaxEvents) events_.pop_front();
  }
  changed_.notify_all();
  return assigned;
}

CommentFeed::WaitResult CommentFeed::collectLocked(std::uint64_t since, const Filter& filter) const {
  WaitResult result;
  result.cursor = revision_;
  result.shutdown = shutdown_;
  if (since < resetRevision_) {
    result.reset = true;
    return result;
  }
  if (since < revision_ && (events_.empty() || events_.front().revision > since + 1)) result.truncated = true;
  for (const auto& event : events_)
    if (event.revision > since && (!filter || filter(event))) result.events.push_back(event);
  return result;
}

CommentFeed::WaitResult CommentFeed::since(std::uint64_t since, const Filter& filter) const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return collectLocked(since, filter);
}

CommentFeed::WaitResult CommentFeed::wait(std::uint64_t since, const Filter& filter, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  std::unique_lock<std::mutex> lock(mutex_);
  const std::uint64_t interrupts = interrupts_;
  for (;;) {
    WaitResult result = collectLocked(since, filter);
    if (!result.events.empty() || result.reset || shutdown_) return result;
    if (interrupts_ != interrupts || changed_.wait_until(lock, deadline) == std::cv_status::timeout) {
      result = collectLocked(since, filter);
      result.timedOut = result.events.empty() && !result.reset && !shutdown_;
      return result;
    }
  }
}

void CommentFeed::interrupt() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    ++interrupts_;
  }
  changed_.notify_all();
}

void CommentFeed::projectReplaced() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    resetRevision_ = ++revision_;
  }
  changed_.notify_all();
}

void CommentFeed::shutdown() {
  {
    const std::lock_guard<std::mutex> lock(mutex_);
    shutdown_ = true;
  }
  changed_.notify_all();
}

bool CommentFeed::isShutdown() const {
  const std::lock_guard<std::mutex> lock(mutex_);
  return shutdown_;
}

}  // namespace maxdaw
