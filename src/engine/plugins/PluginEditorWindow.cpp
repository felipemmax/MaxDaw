#include "engine/plugins/PluginEditorWindow.h"

#include <vector>

#if JUCE_WINDOWS
#include <windows.h>
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
#endif

#include "core/commands/CommandError.h"

namespace maxdaw {

PluginEditorWindow::PluginEditorWindow(juce::AudioProcessor& processor, const juce::String& title,
                                       std::function<void()> onClose)
    : juce::DocumentWindow(title, juce::Colour(0xff202428), juce::DocumentWindow::minimiseButton | juce::DocumentWindow::closeButton),
      onClose_(std::move(onClose)) {
  setUsingNativeTitleBar(true);
  juce::AudioProcessorEditor* editor = processor.hasEditor() ? processor.createEditorAndMakeActive() : nullptr;
  if (editor == nullptr) {
    editor = new juce::GenericAudioProcessorEditor(processor);
    generic_ = true;
  } else {
    generic_ = dynamic_cast<juce::GenericAudioProcessorEditor*>(editor) != nullptr;
  }
  setContentOwned(editor, true);
  setResizable(editor->isResizable(), false);
  setTopLeftPosition(80, 80);
  setVisible(true);
  toFront(false);
}

PluginEditorWindow::~PluginEditorWindow() {
  // The editor must go while its processor is still alive.
  clearContentComponent();
}

void PluginEditorWindow::closeButtonPressed() {
  if (onClose_) {
    // The owner deletes this window; let the click finish unwinding first.
    auto callback = onClose_;
    juce::MessageManager::callAsync(callback);
  }
}

void PluginEditorWindow::setInputEnabled(bool enabled) {
#if JUCE_WINDOWS
  // Plugins open native child windows JUCE's modal state does not reach; disabling the
  // top-level window reaches them all.
  const HWND hwnd = static_cast<HWND>(getWindowHandle());
  if (hwnd == nullptr) return;
  EnableWindow(hwnd, enabled ? TRUE : FALSE);
  if (enabled) return;
  // A knob being dragged goes on getting the mouse in a disabled window until its capture ends.
  if (const HWND captured = GetCapture(); captured != nullptr && (captured == hwnd || IsChild(hwnd, captured)))
    ReleaseCapture();
#else
  if (auto* content = getContentComponent()) content->setEnabled(enabled);
#endif
}

std::pair<int, int> captureWindowToPng(juce::Component& window, const juce::File& file) {
  juce::Image image;
#if JUCE_WINDOWS
  const HWND hwnd = static_cast<HWND>(window.getWindowHandle());
  if (hwnd == nullptr) throw CommandError(errc::state, "The editor window has no native window yet");
  if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
  RECT client{};
  GetClientRect(hwnd, &client);
  const int width = static_cast<int>(client.right - client.left);
  const int height = static_cast<int>(client.bottom - client.top);
  if (width <= 0 || height <= 0) throw CommandError(errc::state, "The editor window has no visible area");

  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;  // top-down
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  const HDC screen = GetDC(nullptr);
  const HDC memory = CreateCompatibleDC(screen);
  const HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
  bool captured = false;
  if (memory != nullptr && bitmap != nullptr && bits != nullptr) {
    const HGDIOBJ previous = SelectObject(memory, bitmap);
    // PW_RENDERFULLCONTENT asks the compositor for the window as it is on screen,
    // which includes child windows drawn with OpenGL / Direct2D / Direct3D.
    captured = PrintWindow(hwnd, memory, PW_CLIENTONLY | PW_RENDERFULLCONTENT) != 0;
    GdiFlush();
    if (captured) {
      image = juce::Image(juce::Image::RGB, width, height, false);
      juce::Image::BitmapData data(image, juce::Image::BitmapData::writeOnly);
      const auto* source = static_cast<const std::uint8_t*>(bits);
      for (int y = 0; y < height; ++y) {
        const std::uint8_t* row = source + static_cast<std::size_t>(y) * static_cast<std::size_t>(width) * 4u;
        for (int x = 0; x < width; ++x)
          data.setPixelColour(x, y, juce::Colour(row[x * 4 + 2], row[x * 4 + 1], row[x * 4]));
      }
    }
    SelectObject(memory, previous);
  }
  if (bitmap != nullptr) DeleteObject(bitmap);
  if (memory != nullptr) DeleteDC(memory);
  ReleaseDC(nullptr, screen);
  if (!captured)
    throw CommandError(errc::io, "Windows could not capture the editor window",
                       "The host needs an interactive desktop session; a locked or disconnected session cannot be captured.");
#else
  // Other platforms: JUCE's own snapshot (does not see natively drawn child views).
  image = window.createComponentSnapshot(window.getLocalBounds());
#endif
  if (!image.isValid()) throw CommandError(errc::io, "The editor window could not be captured");

  file.getParentDirectory().createDirectory();
  file.deleteFile();
  juce::FileOutputStream stream(file);
  if (!stream.openedOk() || !juce::PNGImageFormat().writeImageToStream(image, stream))
    throw CommandError(errc::io, "Cannot write " + file.getFullPathName().toStdString());
  return {image.getWidth(), image.getHeight()};
}

}  // namespace maxdaw
