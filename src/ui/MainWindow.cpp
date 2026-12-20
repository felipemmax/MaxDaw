#include "ui/MainWindow.h"

namespace maxdaw {

namespace {

class MainWindow final : public juce::DocumentWindow {
 public:
  explicit MainWindow(const UiContext& context)
      : juce::DocumentWindow("MaxDaw",
                             juce::Desktop::getInstance().getDefaultLookAndFeel().findColour(
                                 juce::ResizableWindow::backgroundColourId),
                             juce::DocumentWindow::allButtons),
        requestClose_(context.requestClose) {
    setUsingNativeTitleBar(true);
    setResizable(true, false);
    centreWithSize(1280, 800);
  }

  void closeButtonPressed() override {
    if (requestClose_)
      requestClose_();
    else
      juce::JUCEApplicationBase::quit();
  }

 private:
  std::function<void()> requestClose_;
};

}  // namespace

std::unique_ptr<juce::DocumentWindow> createMainWindow(const UiContext& context) {
  return std::make_unique<MainWindow>(context);
}

}  // namespace maxdaw
