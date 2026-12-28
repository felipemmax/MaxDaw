#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace maxdaw {

// One thing someone did to a comment, as seen by comment.wait.
struct CommentEvent {
  std::uint64_t revision = 0;  // assigned by CommentFeed::publish, strictly increasing
  std::string comment;         // comment id
  std::string action;          // "added" | "updated" | "replied" | "resolved" | "reopened" | "removed"
  std::string by;              // caller name
  std::string byKind;          // "human" | "agent"
  std::string assignee;        // the comment's assignee after the change
  std::string text;            // what was said, when the action says something: the reply,
                               // the resolution, the reopen note (shortened); else empty
};

// The comments revision counter plus a bounded log of recent events, and the
// long-poll behind comment.wait. Thread-safe: Session publishes on the main thread,
// waiters block on RPC connection threads. The revision only grows for the life of
// the process (a newly opened project continues the count), so a cursor never
// names two different states.
class CommentFeed {
 public:
  static constexpr std::size_t kMaxEvents = 2000;

  using Filter = std::function<bool(const CommentEvent&)>;

  struct WaitResult {
    std::vector<CommentEvent> events;  // in revision order
    std::uint64_t cursor = 0;          // pass this as `since` next time
    bool timedOut = false;    // or interrupted
    bool shutdown = false;
    bool truncated = false;  // `since` was older than the oldest event kept
    bool reset = false;      // the project was replaced after `since`: no events, re-read the comments
  };

  std::uint64_t revision() const;

  // Assigns the next revision to `event`, stores it and wakes every waiter.
  std::uint64_t publish(CommentEvent event);

  // Events after `since` that pass `filter` (all when it is empty), without waiting.
  WaitResult since(std::uint64_t since, const Filter& filter = {}) const;

  // Like since(), but when nothing matches yet, blocks until a matching event is
  // published, `timeout` passes or shutdown() is called, whichever comes first.
  WaitResult wait(std::uint64_t since, const Filter& filter, std::chrono::milliseconds timeout);

  // Ends the waits that run now, as if their time were over: there is something else to tell
  // those who wait.
  void interrupt();

  // The open project was replaced (opened, created, or reloaded with other comments):
  // events before now name comments of another project. Wakes every waiter; a wait or
  // since() with an older cursor returns at once with `reset` set.
  void projectReplaced();

  // Wakes every waiter; later waits return immediately with `shutdown` set. The host
  // calls this before it joins its RPC threads.
  void shutdown();
  bool isShutdown() const;

 private:
  WaitResult collectLocked(std::uint64_t since, const Filter& filter) const;

  mutable std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<CommentEvent> events_;
  std::uint64_t revision_ = 0;
  std::uint64_t resetRevision_ = 0;  // revision of the last projectReplaced()
  std::uint64_t interrupts_ = 0;
  bool shutdown_ = false;
};

}  // namespace maxdaw
