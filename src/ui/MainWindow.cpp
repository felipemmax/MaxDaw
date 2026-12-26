#include "ui/MainWindow.h"

#include "ui/MainComponent.h"
#include "ui/Theme.h"

namespace maxdaw {

namespace {

// The native frame around ui::MainComponent, which is the whole application UI.
class MainWindow final : public juce::DocumentWindow {
 public:
  explicit MainWindow(const UiContext& context)
      : juce::DocumentWindow("MaxDaw", theme::background, juce::DocumentWindow::allButtons) {
    setUsingNativeTitleBar(true);
    auto content = std::make_unique<ui::MainComponent>(context);
    content_ = content.get();
    content_->onTitleChanged = [this] { setName(content_->windowTitle()); };
    setName(content_->windowTitle());
    // Shortcuts must also work when the frame itself has the focus.
    addKeyListener(content_->keyMappings());
    setContentOwned(content.release(), true);
    setResizable(true, false);
    setResizeLimits(960, 600, 10000, 10000);

    // 1600x900 where the screen allows it, otherwise what fits.
    const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
    const juce::Rectangle<int> available =
        display != nullptr ? display->userBounds.toNearestInt() : juce::Rectangle<int>(0, 0, 1600, 900);
    centreWithSize(std::min(1600, available.getWidth() - 40), std::min(900, available.getHeight() - 60));
  }

  ~MainWindow() override {
    if (content_ != nullptr) removeKeyListener(content_->keyMappings());
    content_ = nullptr;
    clearContentComponent();
  }

  void closeButtonPressed() override { content_->requestClose(); }

  ui::MainComponent& content() { return *content_; }

  bool deferQuit() {
    if (!everShown_ || !content_->hasSomethingToLose()) return false;
    setVisible(true);
    setMinimised(false);
    toFront(true);
    content_->askBeforeQuit();
    return true;
  }

  void visibilityChanged() override {
    juce::DocumentWindow::visibilityChanged();
    // ui.screenshot makes a window that nobody sees.
    if (isVisible()) everShown_ = true;
    // Afterwards: who shows the window brings it to the front next, and its dialogs belong
    // in front of it.
    juce::MessageManager::callAsync([content = juce::Component::SafePointer<ui::MainComponent>(content_)] {
      if (content != nullptr) content->placeTools();
    });
  }

 private:
  ui::MainComponent* content_ = nullptr;
  bool everShown_ = false;
};

}  // namespace

std::unique_ptr<juce::DocumentWindow> createMainWindow(const UiContext& context) {
  return std::make_unique<MainWindow>(context);
}

bool deferQuit(juce::DocumentWindow& window) {
  auto* main = dynamic_cast<MainWindow*>(&window);
  return main != nullptr && main->deferQuit();
}

void showAgentResult(juce::DocumentWindow& window, const json& result) {
  if (auto* main = dynamic_cast<MainWindow*>(&window)) main->content().showAgentResult(result);
}

}  // namespace maxdaw
