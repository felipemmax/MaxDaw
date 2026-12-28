#pragma once

// `maxdaw mcp` for the end-to-end tests, and a project to keep it busy with.

#include "Sandbox.h"

#if defined(_WIN32)

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <utility>

namespace maxdaw::test {

// `maxdaw mcp` with a client that speaks to it message by message.
class McpSession {
 public:
  McpSession(const Sandbox& sandbox, const std::string& clientName) {
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    HANDLE childIn = nullptr, childOut = nullptr;
    REQUIRE(CreatePipe(&childIn, &toServer_, &inherit, 0));
    REQUIRE(CreatePipe(&fromServer_, &childOut, &inherit, 0));
    SetHandleInformation(toServer_, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(fromServer_, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = childIn;
    startup.hStdOutput = childOut;
    startup.hStdError = childOut;
    std::wstring line = files::fromUtf8(sandbox.commandLine({"mcp"})).wstring();
    const BOOL started = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process_);
    CloseHandle(childIn);
    CloseHandle(childOut);
    REQUIRE(started);
    reader_ = std::thread([this] { read(); });
    send({{"id", 1},
          {"method", "initialize"},
          {"params", {{"protocolVersion", "2025-06-18"}, {"clientInfo", {{"name", clientName}}}}}});
    REQUIRE(answer(1).has_value());
  }

  ~McpSession() {
    if (toServer_ != nullptr) CloseHandle(toServer_);
    if (WaitForSingleObject(process_.hProcess, 20000) != WAIT_OBJECT_0)
      TerminateProcess(process_.hProcess, 1);
    reader_.join();
    CloseHandle(fromServer_);
    CloseHandle(process_.hProcess);
    CloseHandle(process_.hThread);
  }
  McpSession(const McpSession&) = delete;
  McpSession& operator=(const McpSession&) = delete;

  void send(json message) const {
    message["jsonrpc"] = "2.0";
    const std::string line = message.dump() + "\n";
    DWORD written = 0;
    REQUIRE(WriteFile(toServer_, line.data(), static_cast<DWORD>(line.size()), &written, nullptr));
  }
  void call(int id, const std::string& tool, const json& arguments) const {
    send({{"id", id},
          {"method", "tools/call"},
          {"params", {{"name", tool}, {"arguments", arguments}}}});
  }
  void run(int id, const std::string& command, const json& params = json::object()) const {
    call(id, "maxdaw_run", {{"command", command}, {"params", params}});
  }
  // The same in another MaxDaw, from then on.
  void runIn(int id, const std::string& instance, const std::string& command,
             const json& params = json::object()) const {
    call(id, "maxdaw_run", {{"instance", instance}, {"command", command}, {"params", params}});
  }
  // The client ends. Whether the server does so too, in time.
  bool leave(double seconds) {
    CloseHandle(std::exchange(toServer_, nullptr));
    return WaitForSingleObject(process_.hProcess, static_cast<DWORD>(seconds * 1000)) == WAIT_OBJECT_0;
  }
  void cancel(int id) const {
    send({{"method", "notifications/cancelled"}, {"params", {{"requestId", id}}}});
  }

  // The answer to request `id`, or nothing when none comes in time.
  std::optional<json> answer(int id, double seconds = 30) {
    std::unique_lock<std::mutex> lock(mutex_);
    const auto find = [&] {
      return std::find_if(messages_.begin(), messages_.end(),
                          [&](const json& one) { return one.value("id", json()) == json(id); });
    };
    if (!arrived_.wait_for(lock, std::chrono::duration<double>(seconds),
                           [&] { return find() != messages_.end(); }))
      return std::nullopt;
    return *find();
  }
  // The JSON a tool call returned: the command's result, or {"error"}.
  json result(int id, double seconds = 30) {
    const auto message = answer(id, seconds);
    INFO("request " << id);
    REQUIRE(message.has_value());
    return json::parse((*message)["result"]["content"][0]["text"].get<std::string>());
  }
  // Until a tool call that asked for progress is further than `fraction`.
  bool progress(double fraction, double seconds = 30) {
    std::unique_lock<std::mutex> lock(mutex_);
    return arrived_.wait_for(lock, std::chrono::duration<double>(seconds), [&] {
      return std::any_of(messages_.begin(), messages_.end(), [&](const json& one) {
        return one.value("/params/progress"_json_pointer, 0.0) > fraction;
      });
    });
  }
  // What the server adds to it; empty when it adds nothing.
  std::string note(int id) {
    const auto message = answer(id);
    REQUIRE(message.has_value());
    return message->value("/result/content/1/text"_json_pointer, std::string());
  }

 private:
  void read() {
    std::string buffer;
    char chunk[4096];
    DWORD received = 0;
    while (ReadFile(fromServer_, chunk, sizeof(chunk), &received, nullptr) && received > 0) {
      buffer.append(chunk, received);
      for (std::size_t end = buffer.find('\n'); end != std::string::npos; end = buffer.find('\n')) {
        const std::lock_guard<std::mutex> lock(mutex_);
        messages_.push_back(json::parse(buffer.substr(0, end), nullptr, false));
        buffer.erase(0, end + 1);
        arrived_.notify_all();
      }
    }
  }

  HANDLE toServer_ = nullptr;
  HANDLE fromServer_ = nullptr;
  PROCESS_INFORMATION process_{};
  std::thread reader_;
  std::mutex mutex_;
  std::condition_variable arrived_;
  std::vector<json> messages_;
};

// A project that takes far longer to export than a test looks at it.
inline void writeLongSong(const Sandbox& sandbox) {
  setEnvironment("MAXDAW_AUDIO", "off");
  sandbox.ok({"project.new", "--name", "Long"});
  const std::string track = sandbox.ok({"track.add"}).at("id").get<std::string>();
  sandbox.ok({"track.setInstrument", "--track", track, "--instrument", "Warm Pad"});
  const std::string clip = sandbox.ok({"clip.write", "--track", track, "--notes", "[D3 F3 A3]:w"})
                               .at("clip")
                               .get<std::string>();
  sandbox.ok({"clip.duplicate", "--clip", clip, "--count", "999"});
  sandbox.ok({"clip.duplicate", "--clip", clip, "--start", "4000", "--count", "900"});
}

}  // namespace maxdaw::test

#endif
