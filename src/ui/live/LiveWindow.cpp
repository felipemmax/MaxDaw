#include "ui/live/LiveWindow.h"

#include <utility>

#if defined(_WIN32)
#include <windows.h>
// after windows.h
#include <shellapi.h>
#endif

#include "core/live/LiveFolder.h"
#include "core/util/AppPaths.h"
#include "ui/live/LiveComponent.h"
#include "ui/live/LiveLook.h"
#include "ui/util/UiText.h"

namespace maxdaw {

namespace {

constexpr int kLeastWidth = 560;
constexpr int kLeastHeight = 480;

// A game, a film or a presentation fills the screen.
bool screenIsTaken() {
#if defined(_WIN32)
  QUERY_USER_NOTIFICATION_STATE state{};
  return SUCCEEDED(SHQueryUserNotificationState(&state)) && (state == QUNS_BUSY || state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE);
#else
  return false;
#endif
}

class LiveWindow final : public juce::DocumentWindow {
 public:
  LiveWindow(const juce::File& program, bool automatic, std::unique_ptr<juce::InterProcessLock> lock, std::function<void()> done)
      : juce::DocumentWindow("MaxDaw Live", look::night, juce::DocumentWindow::allButtons), lock_(std::move(lock)), done_(std::move(done)) {
    live::writeViewer(live::settings().sound);
    setUsingNativeTitleBar(true);
    ui::LiveComponent::Options options;
    options.program = program;
    options.sound = environmentVariable("MAXDAW_AUDIO") != "off";
    options.quiet = screenIsTaken;
    auto content = std::make_unique<ui::LiveComponent>(std::move(options));
    content->onShow = [this] {
      setMinimised(false);
      setVisible(true);
      toFront(true);
    };
    content->onTitle = [this](const juce::String& song) { setName(song.isEmpty() ? juce::String("MaxDaw Live") : song + " - MaxDaw Live"); };
    content->onAlwaysOnTop = [this](bool onTop) { setAlwaysOnTop(onTop); };
    content_ = content.get();
    setContentOwned(content.release(), true);
    setResizable(true, false);
    setResizeLimits(kLeastWidth, kLeastHeight, 10000, 10000);
    const live::Settings settings = live::settings();
    if (settings.bounds.empty() || !restoreWindowStateFromString(ui::toJuce(settings.bounds))) {
      // The title bar comes on top of it, and has to be on the screen.
      const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
      const auto room = display != nullptr ? display->userBounds.toNearestInt() : juce::Rectangle<int>(1280, 720);
      centreWithSize(std::max(kLeastWidth, std::min(getWidth(), room.getWidth() - 40)), std::max(kLeastHeight, std::min(getHeight(), room.getHeight() - 60)));
    }
    setAlwaysOnTop(settings.onTop);
    // It comes up while the human does something else: in front of it, but the keyboard stays
    // where it is (JUCE shows a window without making it the active one).
    setVisible(true);
    if (automatic && screenIsTaken()) setMinimised(true);
  }

  ~LiveWindow() override {
    clearContentComponent();
    // A version of now with each instrument by itself takes gigabytes, and nobody plays it any more.
    ui::NowRenderer::removeOld();
    live::removeViewer();
  }

  void closeButtonPressed() override {
    remember(live::nowMs());
    done_();
  }
  // The system ends the session: that is not the human who does not want it.
  void remember(std::int64_t closedAt) {
    const std::string bounds = ui::toStd(getWindowStateAsString());
    try {
      live::changeSettings([&](live::Settings& settings) {
        settings.bounds = bounds;
        if (closedAt > 0) settings.closedAt = closedAt;
      }, content_->settings());
    } catch (const std::exception&) {
      // It comes up where it was before.
    }
  }

 private:
  ui::LiveComponent* content_ = nullptr;  // as long as the window
  std::unique_ptr<juce::InterProcessLock> lock_;
  std::function<void()> done_;
};

}  // namespace

std::unique_ptr<juce::DocumentWindow> createLiveWindow(const juce::File& program, bool automatic, std::function<void()> done) {
  auto lock = std::make_unique<juce::InterProcessLock>(live::viewerLockName());
  if (!lock->enter(0)) {
    // Hosts that begin side by side all start it: the first one's is there.
    if (!automatic) live::request({{"do", "show"}});
    return nullptr;
  }
  ui::NowRenderer::removeOld();
  return std::make_unique<LiveWindow>(program, automatic, std::move(lock), std::move(done));
}

}  // namespace maxdaw
