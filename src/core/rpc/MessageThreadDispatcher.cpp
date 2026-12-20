#include "core/rpc/MessageThreadDispatcher.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>

#include <juce_events/juce_events.h>

#include "core/commands/CommandError.h"

namespace maxdaw {

struct MessageThreadDispatcher::State {
  std::atomic<bool> shuttingDown{false};
};

namespace {

struct Job {
  enum class Phase { Pending, Running, Done, Abandoned };
  std::function<void()> work;
  std::mutex mutex;
  std::condition_variable changed;
  Phase phase = Phase::Pending;
  std::exception_ptr failure;
};

[[noreturn]] void throwShuttingDown() {
  throw CommandError(errc::state, "The host is shutting down", "Start it again with 'maxdaw host start'.");
}

}  // namespace

MessageThreadDispatcher::MessageThreadDispatcher() : state_(std::make_shared<State>()) {}
MessageThreadDispatcher::~MessageThreadDispatcher() { shutdown(); }

void MessageThreadDispatcher::shutdown() { state_->shuttingDown = true; }

void MessageThreadDispatcher::run(const std::function<void()>& job) const {
  if (juce::MessageManager::existsAndIsCurrentThread()) {
    job();
    return;
  }
  if (state_->shuttingDown) throwShuttingDown();

  // The job lives in a shared_ptr: if we give up waiting, the message thread may
  // still pick it up later, see Abandoned, and drop it without touching our stack.
  auto shared = std::make_shared<Job>();
  shared->work = job;
  const bool posted = juce::MessageManager::callAsync([shared] {
    {
      const std::lock_guard<std::mutex> lock(shared->mutex);
      if (shared->phase != Job::Phase::Pending) return;
      shared->phase = Job::Phase::Running;
    }
    try {
      shared->work();
    } catch (...) {
      shared->failure = std::current_exception();
    }
    {
      const std::lock_guard<std::mutex> lock(shared->mutex);
      shared->phase = Job::Phase::Done;
    }
    shared->changed.notify_all();
  });
  if (!posted) throwShuttingDown();

  std::unique_lock<std::mutex> lock(shared->mutex);
  while (shared->phase != Job::Phase::Done) {
    shared->changed.wait_for(lock, std::chrono::milliseconds(50));
    if (shared->phase == Job::Phase::Pending && state_->shuttingDown) {
      shared->phase = Job::Phase::Abandoned;
      lock.unlock();
      throwShuttingDown();
    }
  }
  lock.unlock();
  if (shared->failure) std::rethrow_exception(shared->failure);
}

Session::MainThreadDispatcher MessageThreadDispatcher::asFunction() const {
  return [this](const std::function<void()>& job) { run(job); };
}

}  // namespace maxdaw
