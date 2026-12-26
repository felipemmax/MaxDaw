// The tests start real programs that open real windows. All of it happens on a Windows
// desktop of its own, so nothing shows on the screen of whoever runs them, and no key they
// press ends up in it. A process gets its desktop from the one that starts it. So this
// program starts itself once more over there, and what the tests start, by whatever means,
// follows, as do the hosts that maxdaw.exe and the launcher start in turn.

#include <optional>
#include <string>

#include <catch2/catch_session.hpp>
#include <catch2/catch_test_macros.hpp>

#if defined(_WIN32)
#include <windows.h>

namespace {

// One for every process: desktops share little memory.
constexpr wchar_t kDesktop[] = L"maxdaw-e2e-tests";

std::wstring desktopName(HDESK desktop) {
  wchar_t name[128] = {};
  GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof name - sizeof(wchar_t), nullptr);
  return name;
}

// The exit code of the tests over there. Nothing when this is the process that runs them:
// it is there already, or there is no right to make a desktop.
std::optional<int> runOnOwnDesktop() {
  if (desktopName(GetThreadDesktop(GetCurrentThreadId())) == kDesktop) return std::nullopt;
  const HDESK desktop = CreateDesktopW(kDesktop, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
  if (desktop == nullptr) return std::nullopt;
  // Whoever ends this process (CTest, after its timeout) ends all of them.
  const HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
  limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);

  std::wstring line = GetCommandLineW();
  std::wstring name = kDesktop;
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  startup.lpDesktop = name.data();
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
  startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  PROCESS_INFORMATION tests{};
  if (CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_SUSPENDED, nullptr, nullptr, &startup, &tests) == 0)
    return 1;
  AssignProcessToJobObject(job, tests.hProcess);
  ResumeThread(tests.hThread);
  WaitForSingleObject(tests.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(tests.hProcess, &code);
  return static_cast<int>(code);
}

}  // namespace

TEST_CASE("what these tests start does not show on the screen", "[e2e]") {
  if (const HDESK allowed = CreateDesktopW(kDesktop, nullptr, nullptr, 0, GENERIC_ALL, nullptr))
    CloseDesktop(allowed);
  else
    SKIP("no right to make a desktop");
  CHECK(desktopName(GetThreadDesktop(GetCurrentThreadId())) == kDesktop);
}
#endif

int main(int argc, char* argv[]) {
#if defined(_WIN32)
  if (const auto code = runOnOwnDesktop()) return *code;
#endif
  return Catch::Session().run(argc, argv);
}
