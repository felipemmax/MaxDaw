#pragma once

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <string>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "core/TestSupport.h"
#include "core/rpc/MessageThreadDispatcher.h"
#include "core/session/MediaFolder.h"
#include "core/util/AppPaths.h"
#include "engine/Engine.h"
#include "ui/MainComponent.h"
#include "ui/MainWindow.h"
#include "ui/commands/UiCommands.h"
#include "ui/util/UiText.h"

#if JUCE_WINDOWS
#include <windows.h>
#endif

namespace maxdaw::test {

// The window as maxdaw-host builds it, around a session and an engine of its own. This
// thread is the message thread: waitFor() lets the window work. All of it is on a desktop
// of its own, so nothing appears on the screen of whoever runs the tests, also when a test
// shows the window or the window asks something.
class WindowFixture {
 public:
  // `closeEndsHost`: see UiContext.
  explicit WindowFixture(bool closeEndsHost = true) : dispatcher_(std::make_unique<MessageThreadDispatcher>()) {
    // What another test of this process chose (a media folder that is gone by now). Only
    // ever in the data directory that TestEnvironment.cpp made.
    REQUIRE(std::getenv("MAXDAW_DATA_DIR") != nullptr);
    std::error_code ec;
    for (const char* settings : {"settings.json", "ui.json"}) std::filesystem::remove(appDataDirectory() / settings, ec);
    session.setMainThreadDispatcher(remote());
    session.setMediaRootSource([] { return media::configuredRoot().path; });
    registerCoreCommands(registry);
    engine.registerCommands(registry);
    registerUiCommands(registry, UiCommandHooks{[this] { return window_.get(); }});
    human_.setCaller(CallerInfo{"human", "human"});
    UiContext context{session, registry, human_, engine, [this] { ++closed; }};
    context.remoteCommandRunning = [this] { return remoteDepth_ > 0; };
    context.commandDone = [this](std::string_view command) { done.emplace_back(command); };
    context.closeEndsHost = closeEndsHost;
    window_ = createMainWindow(context);
  }
  ~WindowFixture() {
    dispatcher_->shutdown();
    window_.reset();
  }

  ui::MainComponent& content() { return *dynamic_cast<ui::MainComponent*>(window_->getContentComponent()); }
  juce::String title() const { return window_->getName(); }
  juce::DocumentWindow& window() { return *window_; }

  // Handles the messages of this thread (timers, answers of worker commands, clicks)
  // until `done`; the test fails when that takes too long.
  static void waitFor(const std::function<bool()>& done, std::source_location from = std::source_location::current()) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!done()) {
      if (std::chrono::steady_clock::now() > deadline) FAIL("what " << from.file_name() << ":" << from.line() << " waits for did not happen");
      dispatchMessages();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }

  // A command run the way a client of the host does: on a thread of its own, with its
  // work on the session done by the message thread.
  struct Client {
    std::atomic<bool> working{false};  // it has reported progress
    std::atomic<bool> ended{false};
    std::optional<json> result;
    std::string failure;
    std::thread thread;
    // It needs the message thread to end.
    ~Client() {
      while (!ended) {
        dispatchMessages();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      thread.join();
    }
  };
  std::unique_ptr<Client> startAgent(const std::string& name, const json& params = json::object()) {
    const CommandSpec* spec = registry.find(name);
    REQUIRE(spec != nullptr);
    auto client = std::make_unique<Client>();
    client->thread = std::thread([this, spec, name, params, &client = *client] {
      CommandContext context = agent_;
      context.setProgressSink([&](double, const std::string&) { client.working = true; });
      try {
        if (spec->thread == CommandThread::Worker)
          client.result = registry.run(context, name, params);
        else
          remote()([&] { client.result = registry.run(context, name, params); });
      } catch (const CommandError& error) {
        client.failure = error.code + ": " + error.what();
      }
      client.ended = true;
    });
    return client;
  }
  json agent(const std::string& name, const json& params = json::object()) {
    const auto client = startAgent(name, params);
    waitFor([&] { return client->ended.load(); });
    INFO(client->failure);
    REQUIRE(client->result.has_value());
    return *client->result;
  }

  // Chooses something in the menu bar, as the human or its shortcut does.
  void menu(const juce::String& name, const juce::String& text) {
    const juce::PopupMenu menu = content().getMenuForIndex(0, name);
    for (juce::PopupMenu::MenuItemIterator item(menu); item.next();) {
      if (item.getItem().text != text) continue;
      REQUIRE(item.getItem().commandManager != nullptr);
      REQUIRE(item.getItem().commandManager->invokeDirectly(item.getItem().itemID, false));
      return;
    }
    INFO("menu item " << text);
    REQUIRE(false);
  }

  // The question or message in front of the window; nullptr without one.
  static juce::AlertWindow* message() {
    auto* modal = juce::ModalComponentManager::getInstance();
    for (int i = 0; i < modal->getNumModalComponents(); ++i)
      if (auto* alert = dynamic_cast<juce::AlertWindow*>(modal->getModalComponent(i))) return alert;
    return nullptr;
  }
  // Waits for the one with this title, and clicks one of its buttons. Returns what it says.
  juce::String answer(const juce::String& title, const juce::String& buttonText) {
    INFO(title);
    waitFor([&] { return message() != nullptr && message()->getName() == title; });
    juce::Component::SafePointer<juce::AlertWindow> alert(message());
    const juce::String text = alert->getDescription();
    click(*alert, buttonText);
    waitFor([&] { return alert == nullptr || !alert->isCurrentlyModal(false); });
    return text;
  }

  // Opens a dialog and waits until it shows its data.
  juce::Component& openDialog(const std::string& name) {
    REQUIRE(content().showDialog(name));
    waitFor([&] { return !content().isDialogLoading(name); });
    juce::Component* dialog = content().screenshotTarget("dialog", {});
    REQUIRE(dialog != nullptr);
    return *dialog;
  }

  // Every line of Help > Command log.
  juce::String commandLog() {
    auto& log = openDialog("log");
    return find<juce::TextEditor>(log)->getText();
  }

  struct OwnDesktop {
#if JUCE_WINDOWS
    // One for every process: desktops share little memory. Without the right to make one,
    // the tests run where they are.
    OwnDesktop() {
      static const HDESK desktop = CreateDesktopW(L"maxdaw-ui-tests", nullptr, nullptr, 0, GENERIC_ALL, nullptr);
      if (desktop != nullptr) SetThreadDesktop(desktop);  // before this thread has a window
    }
#endif
  } ownDesktop;
  struct NoAudioDevice {
#if JUCE_WINDOWS
    NoAudioDevice() { _putenv_s("MAXDAW_AUDIO", "off"); }
#endif
  } noAudioDevice;
  juce::ScopedJuceInitialiser_GUI gui;
  TempDir folder;
  Session session;
  Engine engine{session};
  CommandRegistry registry;
  int closed = 0;  // how often the window asked the host to close it
  std::vector<std::string> done;  // the commands of the window's that succeeded

  // The first component of a type below `parent` that `matches`; nullptr without one.
  template <typename Type>
  static Type* find(juce::Component& parent, const std::function<bool(Type&)>& matches = {}) {
    for (auto* child : parent.getChildren()) {
      if (auto* found = dynamic_cast<Type*>(child); found != nullptr && (!matches || matches(*found))) return found;
      if (auto* deeper = find<Type>(*child, matches)) return deeper;
    }
    return nullptr;
  }
  // The button that says this, whether or not it can be seen.
  static juce::Button& button(juce::Component& dialog, const juce::String& text) {
    auto* found = find<juce::Button>(dialog, [&](juce::Button& each) { return each.getButtonText() == text; });
    INFO("button " << text);
    REQUIRE(found != nullptr);
    return *found;
  }
  // Clicks it the way the mouse does: one that is disabled or hidden cannot be.
  static void click(juce::Component& dialog, const juce::String& text) {
    juce::Button& target = button(dialog, text);
    INFO("button " << text);
    REQUIRE(target.isVisible());
    REQUIRE(target.isEnabled());
    target.triggerClick();
  }
  static bool saysSomewhere(juce::Component& dialog, const juce::String& text) {
    return find<juce::Label>(dialog, [&](juce::Label& label) { return label.getText().contains(text); }) != nullptr ||
           find<ui::TextBlock>(dialog, [&](ui::TextBlock& block) { return block.text().contains(text); }) != nullptr;
  }

 private:
  Session::MainThreadDispatcher remote() {
    return [this](const std::function<void()>& job) {
      dispatcher_->run([this, &job] {
        ++remoteDepth_;
        const juce::ScopeGuard leave{[this] { --remoteDepth_; }};
        job();
      });
    };
  }

  static void dispatchMessages() {
#if JUCE_WINDOWS
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
#endif
  }

  std::unique_ptr<MessageThreadDispatcher> dispatcher_;
  int remoteDepth_ = 0;
  CommandContext human_{session, registry, &engine};
  CommandContext agent_{session, registry, &engine};
  std::unique_ptr<juce::DocumentWindow> window_;
};

}  // namespace maxdaw::test
