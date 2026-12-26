#pragma once

#include <functional>
#include <memory>
#include <string>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

// A native top-level window showing one plugin's editor. It works without the
// MaxDaw main window (the host process always runs a message loop), so an agent on
// a headless host can open a plugin's UI and look at it with plugin.screenshot.

namespace maxdaw {

class PluginEditorWindow final : public juce::DocumentWindow {
 public:
  // Creates the plugin's own editor, or a generic parameter list when it has none.
  // `onClose` is called (on the message thread) when the user closes the window; the
  // owner then destroys it. The window must be destroyed before the processor.
  PluginEditorWindow(juce::AudioProcessor& processor, const juce::String& title, std::function<void()> onClose);
  ~PluginEditorWindow() override;

  void closeButtonPressed() override;
  bool isGenericEditor() const { return generic_; }
  // Off: neither the window nor the controls the plugin draws in it take any input. It can
  // still be captured, and closed by its owner.
  void setInputEnabled(bool enabled);

 private:
  std::function<void()> onClose_;
  bool generic_ = false;
};

// Renders what the window currently shows into a PNG, including content the plugin
// draws itself in child windows (OpenGL, Direct2D), which a JUCE component snapshot
// cannot see. Throws CommandError (E_IO / E_STATE / E_UNSUPPORTED).
// Returns {width, height} in pixels.
std::pair<int, int> captureWindowToPng(juce::Component& window, const juce::File& file);

}  // namespace maxdaw
