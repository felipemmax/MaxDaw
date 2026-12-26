#include "ui/util/TaskbarProgress.h"

#if JUCE_WINDOWS
#include <windows.h>

#include <shobjidl.h>
#endif

namespace maxdaw::ui {

#if JUCE_WINDOWS

struct TaskbarProgress::Native {
  static constexpr ULONGLONG kSteps = 100;

  ITaskbarList3* list = nullptr;
  bool unavailable = false;
  HWND window = nullptr;  // what the taskbar was told last, and about which window
  State state = State::None;
  ULONGLONG step = 0;

  bool ready() {
    if (list != nullptr || unavailable) return list != nullptr;
    // COM is initialised on the message thread by JUCE.
    if (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&list))))
      list = nullptr;
    if (list != nullptr && FAILED(list->HrInit())) {
      list->Release();
      list = nullptr;
    }
    unavailable = list == nullptr;
    return !unavailable;
  }
  ~Native() {
    if (list != nullptr) list->Release();
  }
};

TaskbarProgress::TaskbarProgress() : native_(std::make_unique<Native>()) {}
TaskbarProgress::~TaskbarProgress() = default;

void TaskbarProgress::show(juce::Component& inside, State state, double fraction) {
  const HWND window = static_cast<HWND>(inside.getWindowHandle());
  if (window == nullptr) return;
  const auto step = static_cast<ULONGLONG>(juce::jlimit(0.0, 1.0, fraction) *
                                           static_cast<double>(Native::kSteps));
  Native& native = *native_;
  if (window == native.window && state == native.state && step == native.step) return;
  if (state == State::None && native.state == State::None) return;
  if (!native.ready()) return;
  native.window = window;
  native.state = state;
  native.step = step;
  switch (state) {
    case State::None:
      native.list->SetProgressState(window, TBPF_NOPROGRESS);
      break;
    case State::Running:
      native.list->SetProgressState(window, TBPF_NORMAL);
      native.list->SetProgressValue(window, step, Native::kSteps);
      break;
    case State::Failed:
      native.list->SetProgressValue(window, Native::kSteps, Native::kSteps);
      native.list->SetProgressState(window, TBPF_ERROR);
      break;
  }
}

void TaskbarProgress::callAttention(juce::Component& inside) {
  const HWND window = static_cast<HWND>(inside.getWindowHandle());
  if (window == nullptr || IsWindowVisible(window) == FALSE || juce::Process::isForegroundProcess())
    return;
  FLASHWINFO flash{};
  flash.cbSize = sizeof(flash);
  flash.hwnd = window;
  flash.dwFlags = FLASHW_TRAY | FLASHW_TIMERNOFG;
  flash.uCount = 3;
  FlashWindowEx(&flash);
}

#else

struct TaskbarProgress::Native {};
TaskbarProgress::TaskbarProgress() = default;
TaskbarProgress::~TaskbarProgress() = default;
void TaskbarProgress::show(juce::Component&, State, double) {}
void TaskbarProgress::callAttention(juce::Component&) {}

#endif

}  // namespace maxdaw::ui
