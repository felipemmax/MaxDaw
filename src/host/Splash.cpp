#include "host/Splash.h"

#if defined(_WIN32)

#include <cmath>
#include <future>
#include <thread>

#include <windows.h>

#include <juce_gui_basics/juce_gui_basics.h>

#include "ui/Theme.h"

namespace maxdaw {

namespace {

constexpr int kWidth = 420;
constexpr int kHeight = 132;
constexpr int kMargin = 24;
constexpr int kIconSize = 56;
constexpr int kBarHeight = 4;
constexpr UINT_PTR kTimer = 1;
constexpr double kSweepMs = 1400.0;  // the moving part of the bar crosses it in this time
constexpr UINT kCloseMessage = WM_APP + 1;  // not WM_CLOSE: Alt+F4 must not hide that MaxDaw is starting

COLORREF colourRef(juce::Colour c) { return RGB(c.getRed(), c.getGreen(), c.getBlue()); }

}  // namespace

struct Splash::Impl {
  Impl(const juce::String& titleText, const juce::String& detail, float scaleToUse)
      : scale(scaleToUse), title(titleText), picture(draw(detail)) {
    std::promise<void> shown;
    auto isShown = shown.get_future();
    thread = std::thread([this, &shown] { run(shown); });
    isShown.wait();
  }

  ~Impl() {
    if (window != nullptr) PostMessageW(window, kCloseMessage, reinterpret_cast<WPARAM>(next), 0);
    thread.join();
  }

  int px(int logical) const { return static_cast<int>(std::lround(static_cast<float>(logical) * scale)); }

  // Everything but the icon and the bar, in physical pixels.
  juce::Image draw(const juce::String& detail) const {
    juce::Image image(juce::Image::ARGB, px(kWidth), px(kHeight), true, juce::SoftwareImageType());
    juce::Graphics g(image);
    g.addTransform(juce::AffineTransform::scale(scale));
    const juce::Rectangle<int> all(kWidth, kHeight);
    g.fillAll(theme::panel);
    g.setColour(theme::gridBar);
    g.drawRect(all.toFloat(), 1.0f);
    auto lines = all.reduced(kMargin).withTrimmedLeft(kIconSize + 18).withTrimmedBottom(kBarHeight + 14);
    g.setColour(theme::text);
    g.setFont(theme::font(19.0f, true));
    g.drawText(title, lines.removeFromTop(lines.getHeight() * 3 / 5), juce::Justification::centredLeft, true);
    g.setColour(theme::textDim);
    g.setFont(theme::font(13.0f));
    g.drawText(detail, lines, juce::Justification::topLeft, true);
    return image;
  }

  RECT barArea() const { return {px(kMargin), px(kHeight - kMargin - kBarHeight), px(kWidth - kMargin), px(kHeight - kMargin)}; }

  void paint(HDC dc) const {
    const int width = picture.getWidth();
    const int height = picture.getHeight();
    const juce::Image::BitmapData pixels(picture, juce::Image::BitmapData::readOnly);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof info.bmiHeader;
    info.bmiHeader.biWidth = pixels.lineStride / 4;
    info.bmiHeader.biHeight = -height;  // top row first
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    // The bar is painted on its own, 30 times a second: leave it out, or it flickers.
    const RECT bar = barArea();
    ExcludeClipRect(dc, bar.left, bar.top, bar.right, bar.bottom);
    SetDIBitsToDevice(dc, 0, 0, static_cast<DWORD>(width), static_cast<DWORD>(height), 0, 0, 0, static_cast<UINT>(height),
                      pixels.data, &info, DIB_RGB_COLORS);
    const int size = px(kIconSize);
    if (icon != nullptr) DrawIconEx(dc, px(kMargin), px(kMargin), icon, size, size, 0, nullptr, DI_NORMAL);
    SelectClipRgn(dc, nullptr);
    paintBar(dc);
  }

  void paintBar(HDC dc) const {
    const RECT bar = barArea();
    const int width = static_cast<int>(bar.right - bar.left);
    const int part = width / 4;
    const double phase = std::fmod(static_cast<double>(GetTickCount64() - startedAt) / kSweepMs, 1.0);
    const int from = static_cast<int>(phase * (width + part)) - part;
    const auto fill = [&](int left, int right, juce::Colour colour) {
      const RECT area{bar.left + juce::jlimit(0, width, left), bar.top, bar.left + juce::jlimit(0, width, right), bar.bottom};
      if (area.right <= area.left) return;
      const HBRUSH brush = CreateSolidBrush(colourRef(colour));
      FillRect(dc, &area, brush);
      DeleteObject(brush);
    };
    fill(0, from, theme::panelRaised);
    fill(from, from + part, theme::accent);
    fill(from + part, width, theme::panelRaised);
  }

  static LRESULT CALLBACK handle(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
      case WM_ERASEBKGND:
        return 1;
      case WM_PAINT: {
        PAINTSTRUCT paint;
        const HDC dc = BeginPaint(hwnd, &paint);
        if (self != nullptr) self->paint(dc);
        EndPaint(hwnd, &paint);
        return 0;
      }
      case WM_TIMER:
        if (self != nullptr) {
          const HDC dc = GetDC(hwnd);
          self->paintBar(dc);
          ReleaseDC(hwnd, dc);
        }
        return 0;
      case WM_CLOSE:
        return 0;
      case kCloseMessage:
        if (wParam != 0 && GetForegroundWindow() == hwnd) SetForegroundWindow(reinterpret_cast<HWND>(wParam));
        DestroyWindow(hwnd);
        return 0;
      case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
      default:
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
  }

  void run(std::promise<void>& shown) {
    const HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.lpfnWndProc = handle;
    type.hInstance = module;
    type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32650));  // IDC_APPSTARTING: arrow with the busy sign
    type.lpszClassName = L"MaxDawSplash";
    // The program's own icon, under the name juce_add_gui_app gives it.
    const wchar_t* iconName = L"IDI_ICON1";
    type.hIcon = LoadIconW(module, iconName);
    RegisterClassW(&type);
    icon = static_cast<HICON>(LoadImageW(module, iconName, IMAGE_ICON, px(kIconSize), px(kIconSize), LR_DEFAULTCOLOR));

    MONITORINFO monitor{};
    monitor.cbSize = sizeof monitor;
    GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor);  // where the main window opens too
    const RECT& work = monitor.rcWork;
    const int width = px(kWidth);
    const int height = px(kHeight);
    // Not topmost: a dialog a plugin shows while it loads must not end up behind this.
    window = CreateWindowExW(WS_EX_APPWINDOW, type.lpszClassName, title.toWideCharPointer(), WS_POPUP,
                             (work.left + work.right - width) / 2, (work.top + work.bottom - height) / 2, width, height, nullptr,
                             nullptr, module, nullptr);
    if (window == nullptr) {
      shown.set_value();
      return;
    }
    startedAt = GetTickCount64();
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    ShowWindow(window, SW_SHOWNORMAL);
    SetForegroundWindow(window);
    UpdateWindow(window);
    SetTimer(window, kTimer, 33, nullptr);
    shown.set_value();
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (icon != nullptr) DestroyIcon(icon);
  }

  const float scale;
  const juce::String title;
  const juce::Image picture;
  HICON icon = nullptr;
  HWND window = nullptr;  // written before `shown`, read by the message thread after it
  HWND next = nullptr;    // message thread only
  ULONGLONG startedAt = 0;
  std::thread thread;
};

Splash::Splash(const juce::String& title, const juce::String& detail) {
  // Asking for the displays first also makes this process DPI aware, before any window exists.
  const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
  impl_ = std::make_unique<Impl>(title, detail, display != nullptr ? static_cast<float>(display->scale) : 1.0f);
}

void Splash::activateAfterwards(void* nativeWindow) { impl_->next = static_cast<HWND>(nativeWindow); }

}  // namespace maxdaw

#else

namespace maxdaw {

struct Splash::Impl {};
Splash::Splash(const juce::String&, const juce::String&) {}
void Splash::activateAfterwards(void*) {}

}  // namespace maxdaw

#endif

namespace maxdaw {

Splash::~Splash() = default;

}  // namespace maxdaw
