#pragma once

#include <functional>
#include <memory>

#include "core/session/Session.h"

namespace maxdaw {

// Runs jobs on the JUCE message thread and waits for them, for RPC connection
// threads and Worker commands (plug it into makeCommandHandler and
// Session::setMainThreadDispatcher).
//
// Shutdown: a thread waiting here cannot be joined from the message thread, since
// its job would never get to run. Call shutdown() first; waiters whose job has not
// started give up with CommandError E_STATE, and new calls are refused.
class MessageThreadDispatcher {
 public:
  MessageThreadDispatcher();
  ~MessageThreadDispatcher();

  // Runs `job` on the message thread and returns when it finished. Called on the
  // message thread it runs inline. Exceptions thrown by the job are rethrown here.
  void run(const std::function<void()>& job) const;

  void shutdown();

  // The same thing as a std::function; valid while this object lives.
  Session::MainThreadDispatcher asFunction() const;

 private:
  struct State;
  std::shared_ptr<State> state_;
};

}  // namespace maxdaw
