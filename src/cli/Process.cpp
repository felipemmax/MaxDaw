#include "cli/Process.h"

#include <juce_core/juce_core.h>

#include "core/util/Files.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace maxdaw {

std::filesystem::path executableDirectory() {
  const juce::File exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
  return files::fromUtf8(exe.getParentDirectory().getFullPathName().toStdString());
}

#if defined(_WIN32)

namespace {

// Quotes one argument the way CommandLineToArgvW / the MSVC runtime will unquote it.
std::wstring quoteArgument(const std::wstring& arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
  std::wstring out = L"\"";
  std::size_t backslashes = 0;
  for (const wchar_t c : arg) {
    if (c == L'\\') {
      ++backslashes;
      continue;
    }
    if (c == L'"') {
      out.append(backslashes * 2 + 1, L'\\');
    } else {
      out.append(backslashes, L'\\');
    }
    backslashes = 0;
    out += c;
  }
  out.append(backslashes * 2, L'\\');
  out += L'"';
  return out;
}

}  // namespace

struct SpawnedProcess::State {
  HANDLE process = nullptr;
  ~State() {
    if (process != nullptr) CloseHandle(process);
  }
};

std::optional<int> SpawnedProcess::exitCode() const {
  DWORD code = 0;
  if (!state_ || GetExitCodeProcess(state_->process, &code) == 0 || code == STILL_ACTIVE) return std::nullopt;
  return static_cast<int>(code);
}

SpawnedProcess spawnDetached(const std::filesystem::path& executable, const std::vector<std::string>& args,
                             const std::filesystem::path& workingDirectory) {
  std::wstring commandLine = quoteArgument(executable.wstring());
  for (const auto& arg : args) commandLine += L" " + quoteArgument(juce::String::fromUTF8(arg.c_str()).toWideCharPointer());

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  const DWORD flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT;
  SpawnedProcess spawned;
  if (!CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, /*bInheritHandles=*/FALSE, flags,
                      nullptr, workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startup, &process))
    return spawned;
  CloseHandle(process.hThread);
  spawned.pid_ = static_cast<long long>(process.dwProcessId);
  spawned.state_ = std::make_shared<SpawnedProcess::State>();
  spawned.state_->process = process.hProcess;
  return spawned;
}

#else

struct SpawnedProcess::State {
  pid_t pid = 0;
  std::optional<int> exitCode;
};

std::optional<int> SpawnedProcess::exitCode() const {
  if (!state_) return std::nullopt;
  if (!state_->exitCode) {
    int status = 0;
    if (waitpid(state_->pid, &status, WNOHANG) == state_->pid)
      state_->exitCode = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
  }
  return state_->exitCode;
}

SpawnedProcess spawnDetached(const std::filesystem::path& executable, const std::vector<std::string>& args,
                             const std::filesystem::path& workingDirectory) {
  SpawnedProcess spawned;
  const pid_t pid = fork();
  if (pid < 0) return spawned;
  if (pid > 0) {
    spawned.pid_ = static_cast<long long>(pid);
    spawned.state_ = std::make_shared<SpawnedProcess::State>();
    spawned.state_->pid = pid;
    return spawned;
  }

  setsid();
  if (!workingDirectory.empty() && chdir(workingDirectory.c_str()) != 0) _exit(126);
  const int devNull = open("/dev/null", O_RDWR);
  if (devNull >= 0) {
    dup2(devNull, STDIN_FILENO);
    dup2(devNull, STDOUT_FILENO);
    dup2(devNull, STDERR_FILENO);
  }
  for (int fd = 3; fd < 1024; ++fd) close(fd);

  std::vector<std::string> storage;
  storage.push_back(executable.string());
  storage.insert(storage.end(), args.begin(), args.end());
  std::vector<char*> argv;
  for (auto& item : storage) argv.push_back(item.data());
  argv.push_back(nullptr);
  execv(storage.front().c_str(), argv.data());
  _exit(127);
}

#endif

}  // namespace maxdaw
