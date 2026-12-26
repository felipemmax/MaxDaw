#include "core/util/ChildProcess.h"

#include <algorithm>
#include <map>
#include <memory>
#include <system_error>
#include <thread>

#include <juce_core/juce_core.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "core/commands/CommandError.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"

#if !defined(_WIN32)
extern char** environ;
#endif

namespace maxdaw {

namespace {

[[noreturn]] void failToStart(const std::filesystem::path& executable, const std::string& why) {
  throw CommandError(errc::io, "Cannot run " + files::toUtf8(executable) + ": " + why);
}

}  // namespace

#if defined(_WIN32)

namespace {

std::wstring toWide(const std::string& utf8) { return juce::String::fromUTF8(utf8.c_str()).toWideCharPointer(); }

// Closes a handle once, at the latest when it goes out of scope.
class Handle {
 public:
  Handle() = default;
  ~Handle() { close(); }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
  HANDLE* out() { return &handle_; }
  HANDLE get() const { return handle_; }
  void set(HANDLE handle) { handle_ = handle; }
  void close() {
    if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    handle_ = nullptr;
  }

 private:
  HANDLE handle_ = nullptr;
};

// Quotes one argument the way CommandLineToArgvW and the C runtime take it apart again.
void appendArgument(std::wstring& line, const std::wstring& arg) {
  if (!line.empty()) line += L' ';
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) {
    line += arg;
    return;
  }
  line += L'"';
  std::size_t backslashes = 0;
  for (const wchar_t c : arg) {
    if (c == L'\\') {
      ++backslashes;
      continue;
    }
    line.append(c == L'"' ? backslashes * 2 + 1 : backslashes, L'\\');
    backslashes = 0;
    line += c;
  }
  line.append(backslashes * 2, L'\\');
  line += L'"';
}

// "NAME=value\0NAME=value\0\0", sorted by name without regard to case, as Windows wants it.
std::vector<wchar_t> environmentBlock(const ChildProcessOptions& options) {
  struct NoCase {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
      return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    }
  };
  std::map<std::wstring, std::wstring, NoCase> variables;
  wchar_t* const all = GetEnvironmentStringsW();
  for (const wchar_t* entry = all; entry != nullptr && *entry != 0; entry += wcslen(entry) + 1) {
    const std::wstring text = entry;
    // From the second character: "=C:=C:\dir" is how the directory of a drive is kept.
    const auto equals = text.find(L'=', 1);
    if (equals != std::wstring::npos) variables[text.substr(0, equals)] = text.substr(equals + 1);
  }
  if (all != nullptr) FreeEnvironmentStringsW(all);
  for (const auto& [name, value] : options.environment) {
    if (value)
      variables[toWide(name)] = toWide(*value);
    else
      variables.erase(toWide(name));
  }
  std::vector<wchar_t> block;
  for (const auto& [name, value] : variables) {
    const std::wstring entry = name + L"=" + value;
    block.insert(block.end(), entry.begin(), entry.end());
    block.push_back(0);
  }
  if (block.empty()) block.push_back(0);
  block.push_back(0);
  return block;
}

void readAll(HANDLE pipe, std::string& into) {
  char buffer[16384];
  DWORD count = 0;
  while (ReadFile(pipe, buffer, sizeof buffer, &count, nullptr) && count > 0) into.append(buffer, count);
}

void writeAll(HANDLE pipe, const std::string& text) {
  std::size_t written = 0;
  while (written < text.size()) {
    DWORD count = 0;
    const auto chunk = static_cast<DWORD>(std::min<std::size_t>(text.size() - written, 1 << 16));
    if (!WriteFile(pipe, text.data() + written, chunk, &count, nullptr)) return;  // it does not read any more
    written += count;
  }
}

}  // namespace

ChildProcessResult runChildProcess(const std::filesystem::path& executable, const std::vector<std::string>& args,
                                   const ChildProcessOptions& options) {
  const auto lastError = [] { return std::system_category().message(static_cast<int>(GetLastError())); };

  Handle inRead, inWrite, outRead, outWrite, errRead, errWrite;
  SECURITY_ATTRIBUTES inheritable{sizeof inheritable, nullptr, TRUE};
  if (!CreatePipe(inRead.out(), inWrite.out(), &inheritable, 0) || !CreatePipe(outRead.out(), outWrite.out(), &inheritable, 0) ||
      !CreatePipe(errRead.out(), errWrite.out(), &inheritable, 0))
    failToStart(executable, lastError());

  // The child gets its three ends and nothing else: another handle that slipped in (a
  // pipe of a child started by another thread, a project file) would stay open in it.
  HANDLE inherited[] = {inRead.get(), outWrite.get(), errWrite.get()};
  SIZE_T size = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
  std::vector<char> attributeMemory(size);
  auto* const attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeMemory.data());
  if (!InitializeProcThreadAttributeList(attributes, 1, 0, &size)) failToStart(executable, lastError());
  const std::unique_ptr<std::remove_pointer_t<LPPROC_THREAD_ATTRIBUTE_LIST>, decltype(&DeleteProcThreadAttributeList)> cleanUp(
      attributes, &DeleteProcThreadAttributeList);
  if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof inherited, nullptr, nullptr))
    failToStart(executable, lastError());

  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof startup;
  startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  startup.StartupInfo.hStdInput = inRead.get();
  startup.StartupInfo.hStdOutput = outWrite.get();
  startup.StartupInfo.hStdError = errWrite.get();
  startup.lpAttributeList = attributes;

  std::wstring commandLine;
  appendArgument(commandLine, executable.wstring());
  for (const auto& arg : args) appendArgument(commandLine, toWide(arg));
  std::vector<wchar_t> environment = environmentBlock(options);

  // A job, so that a timeout also ends what the program has started. Suspended until it
  // is in the job.
  Handle job;
  job.set(CreateJobObjectW(nullptr, nullptr));
  PROCESS_INFORMATION started{};
  const DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT;
  if (!CreateProcessW(executable.c_str(), commandLine.data(), nullptr, nullptr, TRUE, flags, environment.data(),
                      options.workingDirectory.empty() ? nullptr : options.workingDirectory.c_str(), &startup.StartupInfo, &started))
    failToStart(executable, lastError());
  Handle process, thread;
  process.set(started.hProcess);
  thread.set(started.hThread);
  AssignProcessToJobObject(job.get(), process.get());
  ResumeThread(thread.get());
  inRead.close();
  outWrite.close();
  errWrite.close();

  ChildProcessResult result;
  std::thread readOut([&] { readAll(outRead.get(), result.out); });
  std::thread readErr([&] { readAll(errRead.get(), result.err); });
  std::thread writeIn([&] {
    writeAll(inWrite.get(), options.input);
    inWrite.close();
  });
  result.timedOut = WaitForSingleObject(process.get(), static_cast<DWORD>(options.timeout.count())) != WAIT_OBJECT_0;
  if (!result.timedOut) {
    DWORD code = 0;
    GetExitCodeProcess(process.get(), &code);
    result.exitCode = static_cast<int>(code);
    // Something it left running may hold the pipes: do not wait for that for ever.
    const HANDLE readers[] = {readOut.native_handle(), readErr.native_handle()};
    WaitForMultipleObjects(2, readers, TRUE, 3000);
  }
  TerminateJobObject(job.get(), 1);
  if (result.timedOut) TerminateProcess(process.get(), 1);  // when it could not be put into the job
  readOut.join();
  readErr.join();
  writeIn.join();
  return result;
}

#else

namespace {

struct Pipe {
  int ends[2] = {-1, -1};
  Pipe() {
    if (::pipe(ends) != 0) ends[0] = ends[1] = -1;
    for (const int end : ends)
      if (end >= 0) ::fcntl(end, F_SETFD, FD_CLOEXEC);
  }
  ~Pipe() {
    close(0);
    close(1);
  }
  void close(int which) {
    if (ends[which] >= 0) ::close(ends[which]);
    ends[which] = -1;
  }
};

void readAll(int pipe, std::string& into) {
  char buffer[16384];
  ssize_t count = 0;
  while ((count = ::read(pipe, buffer, sizeof buffer)) > 0) into.append(buffer, static_cast<std::size_t>(count));
}

}  // namespace

ChildProcessResult runChildProcess(const std::filesystem::path& executable, const std::vector<std::string>& args,
                                   const ChildProcessOptions& options) {
  Pipe in, out, err;
  if (in.ends[0] < 0 || out.ends[0] < 0 || err.ends[0] < 0) failToStart(executable, "no pipes left");

  // Everything that allocates happens before fork().
  std::map<std::string, std::string> variables;
  for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
    const std::string text = *entry;
    const auto equals = text.find('=');
    if (equals != std::string::npos) variables[text.substr(0, equals)] = text.substr(equals + 1);
  }
  for (const auto& [name, value] : options.environment) {
    if (value)
      variables[name] = *value;
    else
      variables.erase(name);
  }
  std::vector<std::string> environment, arguments = {executable.string()};
  for (const auto& [name, value] : variables) environment.push_back(name + "=" + value);
  arguments.insert(arguments.end(), args.begin(), args.end());
  std::vector<char*> envp, argv;
  for (auto& entry : environment) envp.push_back(entry.data());
  for (auto& arg : arguments) argv.push_back(arg.data());
  envp.push_back(nullptr);
  argv.push_back(nullptr);

  const pid_t pid = ::fork();
  if (pid < 0) failToStart(executable, "no processes left");
  if (pid == 0) {
    ::setpgid(0, 0);
    ::dup2(in.ends[0], STDIN_FILENO);
    ::dup2(out.ends[1], STDOUT_FILENO);
    ::dup2(err.ends[1], STDERR_FILENO);
    if (!options.workingDirectory.empty() && ::chdir(options.workingDirectory.c_str()) != 0) ::_exit(127);
    ::execve(argv.front(), argv.data(), envp.data());
    ::_exit(127);
  }
  in.close(0);
  out.close(1);
  err.close(1);

  ChildProcessResult result;
  std::thread readOut([&] { readAll(out.ends[0], result.out); });
  std::thread readErr([&] { readAll(err.ends[0], result.err); });
  std::thread writeIn([&] {
    std::signal(SIGPIPE, SIG_IGN);
    std::size_t written = 0;
    while (written < options.input.size()) {
      const ssize_t count = ::write(in.ends[1], options.input.data() + written, options.input.size() - written);
      if (count <= 0) break;
      written += static_cast<std::size_t>(count);
    }
    in.close(1);
  });
  const auto deadline = std::chrono::steady_clock::now() + options.timeout;
  int status = 0;
  while (::waitpid(pid, &status, WNOHANG) == 0) {
    if (std::chrono::steady_clock::now() >= deadline) {
      result.timedOut = true;
      ::kill(-pid, SIGKILL);
      ::waitpid(pid, &status, 0);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  if (!result.timedOut && WIFEXITED(status)) result.exitCode = WEXITSTATUS(status);
  readOut.join();
  readErr.join();
  writeIn.join();
  return result;
}

#endif

std::optional<std::filesystem::path> findInPath(const std::string& name) {
#if defined(_WIN32)
  constexpr char separator = ';';
  const std::string file = name + ".exe";
#else
  constexpr char separator = ':';
  const std::string file = name;
#endif
  const std::string path = environmentVariable("PATH");
  for (std::size_t start = 0; start <= path.size();) {
    std::size_t end = path.find(separator, start);
    if (end == std::string::npos) end = path.size();
    std::string folder = path.substr(start, end - start);
    start = end + 1;
    if (folder.size() >= 2 && folder.front() == '"' && folder.back() == '"') folder = folder.substr(1, folder.size() - 2);
    const std::filesystem::path directory = files::fromUtf8(folder);
    std::error_code ec;
    if (directory.is_absolute() && std::filesystem::is_regular_file(directory / files::fromUtf8(file), ec))
      return directory / files::fromUtf8(file);
  }
  return std::nullopt;
}

}  // namespace maxdaw
