#include "core/util/DetachedProcess.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace maxdaw {

#if defined(_WIN32)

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
                             const std::filesystem::path& workingDirectory, const EnvironmentChanges& environment) {
  std::wstring commandLine;
  appendArgument(commandLine, executable.wstring());
  for (const auto& arg : args) appendArgument(commandLine, toWide(arg));
  std::vector<wchar_t> variables = environmentBlock(environment);

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  const DWORD flags = DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP | CREATE_UNICODE_ENVIRONMENT;
  SpawnedProcess spawned;
  if (!CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, /*bInheritHandles=*/FALSE, flags,
                      variables.data(), workingDirectory.empty() ? nullptr : workingDirectory.c_str(), &startup, &process))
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
                             const std::filesystem::path& workingDirectory, const EnvironmentChanges& environment) {
  // Everything that allocates happens before fork().
  std::vector<std::string> variables = environmentList(environment), storage = {executable.string()};
  storage.insert(storage.end(), args.begin(), args.end());
  std::vector<char*> envp, argv;
  for (auto& variable : variables) envp.push_back(variable.data());
  for (auto& item : storage) argv.push_back(item.data());
  envp.push_back(nullptr);
  argv.push_back(nullptr);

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

  execve(argv.front(), argv.data(), envp.data());
  _exit(127);
}

#endif

}  // namespace maxdaw
