#pragma once

#include <stdexcept>
#include <string>
#include <utility>

#include "core/Json.h"

namespace maxdaw {

// Stable error codes. Front-ends pass them through unchanged.
namespace errc {
inline constexpr const char* notFound = "E_NOT_FOUND";       // unknown id / command / file
inline constexpr const char* invalid = "E_INVALID";          // bad params or invalid project data
inline constexpr const char* state = "E_STATE";              // valid request, wrong moment
inline constexpr const char* io = "E_IO";                    // filesystem / socket failure
inline constexpr const char* plugin = "E_PLUGIN";            // plugin failed to load / crashed
inline constexpr const char* unsupported = "E_UNSUPPORTED";  // not available in this build / host
inline constexpr const char* internal = "E_INTERNAL";        // unexpected exception (a bug)
inline constexpr const char* usage = "E_USAGE";              // malformed command line (CLI exit code 2)
inline constexpr const char* connection = "E_CONNECTION";    // host unreachable (CLI exit code 3)
inline constexpr const char* unauthorized = "E_UNAUTHORIZED";  // RPC token missing or wrong
inline constexpr const char* cancelled = "E_CANCELLED";  // stopped on request (render.cancel)
inline constexpr const char* timeout = "E_TIMEOUT";  // client gave up waiting (--timeout); the host may still finish
}  // namespace errc

// The one exception type command handlers throw. `what()` is the message, `hint`
// is a single actionable sentence telling the caller how to recover (may be empty).
struct CommandError : std::runtime_error {
  CommandError(std::string errorCode, const std::string& message, std::string hintText = {})
      : std::runtime_error(message), code(std::move(errorCode)), hint(std::move(hintText)) {}

  std::string code;
  std::string hint;

  // {"code": "...", "message": "...", "hint": "..."} — hint omitted when empty.
  json toJson() const {
    json j = {{"code", code}, {"message", what()}};
    if (!hint.empty()) j["hint"] = hint;
    return j;
  }
};

}  // namespace maxdaw
