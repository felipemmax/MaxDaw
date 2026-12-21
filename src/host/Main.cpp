// maxdaw-host: owns the Session, the engine, the RPC server and (unless
// --headless) the window. One host = one open project.
//
//   maxdaw-host [--headless] [--instance <name>] [--project <dir>]

#include <chrono>
#include <functional>
#include <memory>
#include <optional>

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/Version.h"
#include "core/commands/CoreCommands.h"
#include "core/commands/Schema.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/MessageThreadDispatcher.h"
#include "core/rpc/RpcServer.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"
#include "engine/Engine.h"
#include "engine/plugins/PluginScanner.h"
#include "ui/MainWindow.h"
#include "ui/commands/UiCommands.h"
#include "ui/pianoroll/PianoRollDebug.h"

namespace maxdaw {

namespace {

struct HostOptions {
  bool headless = false;
  std::string instance;
  std::string projectDir;
};

HostOptions parseOptions(const juce::StringArray& args) {
  HostOptions options;
  std::string instance;
  for (int i = 0; i < args.size(); ++i) {
    const juce::String& arg = args[i];
    const auto valueOf = [&](const char* flag) -> std::optional<std::string> {
      const juce::String prefix = juce::String(flag) + "=";
      if (arg.startsWith(prefix)) return arg.substring(prefix.length()).unquoted().toStdString();
      if (arg == flag && i + 1 < args.size()) return args[++i].unquoted().toStdString();
      return std::nullopt;
    };
    if (arg == "--headless")
      options.headless = true;
    else if (const auto value = valueOf("--instance"))
      instance = *value;
    else if (const auto dir = valueOf("--project"))
      options.projectDir = *dir;
  }
  options.instance = resolveInstanceName(instance);
  return options;
}

// Where a host that failed to start leaves its reason, for the CLI that spawned it
// (a GUI-subsystem process has no console to print to).
std::filesystem::path startupErrorFile(const std::string& instance) {
  return instancesDirectory() / files::fromUtf8(instance + ".error.txt");
}

}  // namespace

class HostApplication final : public juce::JUCEApplication {
  struct InstanceAlreadyRunning {};

 public:
  const juce::String getApplicationName() override { return "MaxDaw"; }
  const juce::String getApplicationVersion() override { return kVersion; }
  // Several hosts may run side by side under different --instance names.
  bool moreThanOneInstanceAllowed() override { return true; }

  void initialise(const juce::String&) override {
    // Plugin scanner child (maxdaw-host --scan-plugin <file> ...): scans one plugin file and
    // ends the process right there; nothing of the host is started. See PluginScanner.h.
    if (runPluginScanChildIfRequested(getCommandLineParameterArray())) return;
    // Plugin scanner children start in other directories: they must find the same data.
    exportAbsoluteDataDirectory();
    options_ = parseOptions(getCommandLineParameterArray());
    try {
      start();
    } catch (const InstanceAlreadyRunning&) {
      // Not a failure worth a report: the client that spawned us talks to the other
      // host. The exit code alone tells it so, and no file is left behind.
      setApplicationReturnValue(kExitInstanceAlreadyRunning);
      quit();
    } catch (const std::exception& e) {
      reportStartupFailure(e.what());
      if (instanceLock_) removeStartingMarker(options_.instance, instancesDirectory());
      setApplicationReturnValue(1);
      quit();
    }
  }

  void shutdown() override {
    // Order matters: release RPC threads waiting for the message thread, then join
    // them, and only then tear down what their handlers use. comment.wait long-polls
    // on RPC threads: wake those too, or joining them would wait out their timeout.
    if (session_) session_->commentFeed().shutdown();
    dispatcher_.shutdown();
    if (server_) server_->stop();
    if (ownsInstanceFile_) removeInstanceFile(options_.instance, instancesDirectory());
    window_.reset();
    server_.reset();
    windowContext_.reset();
    context_.reset();
    registry_.reset();
    engine_.reset();
    session_.reset();
    instanceLock_.reset();
  }

  // The OS ends the session (log off, shut down) or the user quits from the system. A
  // window with unsaved work asks first, as its close button does, and the quit waits
  // for the answer (Windows then shows MaxDaw as blocking the shutdown). A headless
  // host has nobody to ask and quits.
  void systemRequestedQuit() override {
    if (window_ != nullptr && !options_.headless && session_ && session_->isDirty()) {
      showWindow();
      if (juce::ModalComponentManager::getInstance()->getNumModalComponents() == 0) window_->closeButtonPressed();
      return;
    }
    quit();
  }

 private:
  void start() {
    if (!isValidInstanceName(options_.instance))
      throw CommandError(errc::invalid, "Invalid instance name '" + options_.instance + "'");
    // One host per instance name (per data directory). The lock is held for the
    // life of the process, so two hosts started at the same moment cannot both win
    // and then overwrite each other's discovery file.
    const std::string lockName = instanceLockName(options_.instance, instancesDirectory());
    instanceLock_ = std::make_unique<juce::InterProcessLock>(juce::String::fromUTF8(lockName.c_str()));
    if (!instanceLock_->enter(0)) {
      instanceLock_.reset();
      throw InstanceAlreadyRunning{};
    }
    // Loading the project below can take long: clients whose own host lost the race
    // for the lock wait for this one meanwhile.
    writeStartingMarker(options_.instance, instancesDirectory());
    std::error_code ec;
    std::filesystem::remove(startupErrorFile(options_.instance), ec);

    session_ = std::make_unique<Session>();
    session_->setMainThreadDispatcher(remoteDispatcher());
    engine_ = std::make_unique<Engine>(*session_);

    registry_ = std::make_unique<CommandRegistry>();
    registerCoreCommands(*registry_);
    engine_->registerCommands(*registry_);
    registerHostCommands();
    context_ = std::make_unique<CommandContext>(*session_, *registry_, engine_.get());
    // The window's own context: its caller is the human at the keyboard (the window
    // replaces the name with the one set in Options > Your name). RPC calls copy
    // context_ instead, so the two never share a caller.
    windowContext_ = std::make_unique<CommandContext>(*session_, *registry_, engine_.get());
    windowContext_->setCaller(CallerInfo{"human", "human"});
    registerWindowCommands();

    if (!options_.projectDir.empty()) session_->load(files::fromUtf8(options_.projectDir));

    server_ = std::make_unique<RpcServer>(token_, makeCommandHandler(*registry_, *context_, remoteDispatcher()));
    server_->start();
    startedAt_ = std::chrono::steady_clock::now();

    if (!options_.headless) showWindow();

    // Last step: the file tells clients the host is ready to take commands.
    InstanceInfo info;
    info.name = options_.instance;
    info.pid = currentProcessId();
    info.startedAt = processStartTime(info.pid);
    info.port = server_->port();
    info.token = token_;
    info.version = kVersion;
    writeInstanceFile(info, instancesDirectory());
    ownsInstanceFile_ = true;
    removeStartingMarker(options_.instance, instancesDirectory());
  }

  // ---------------------------------------------------------------------------
  // UI PLUG-IN POINT. The whole GUI enters the host through createMainWindow; it is
  // not called until a window is wanted. Replace/extend createMainWindow in src/ui,
  // not this.
  // ---------------------------------------------------------------------------
  UiContext uiContext() {
    UiContext ui{*session_, *registry_, *windowContext_, *engine_, [this] { windowCloseRequested(); }};
    ui.remoteCommandRunning = [this] { return remoteDepth_ > 0; };
    ui.closeEndsHost = !options_.headless;
    return ui;
  }

  // Creates the window without showing it (ui.screenshot works on a headless host).
  juce::DocumentWindow* ensureWindow() {
    if (!window_) window_ = createMainWindow(uiContext());
    return window_.get();
  }

  void showWindow() {
    ensureWindow();
    window_->setVisible(true);
    window_->setMinimised(false);
    window_->toFront(true);
  }

  void hideWindow() {
    if (window_) window_->setVisible(false);
  }

  bool isWindowVisible() const { return window_ != nullptr && window_->isVisible(); }

  // A host an agent started headless keeps serving it when the human closes the
  // window they opened on top of it; a host started with a window quits with it.
  // Either way the human expects silence: a hidden host must not keep playing.
  void windowCloseRequested() {
    if (options_.headless) {
      stopTransportForHuman();
      hideWindow();
    } else {
      quit();
    }
  }

  // Through the command, as the window's caller, so a recording in progress is kept as
  // clips and the command log shows who stopped it. Closing must not fail because of it.
  void stopTransportForHuman() {
    try {
      registry_->run(*windowContext_, "transport.stop", json::object());
    } catch (const std::exception&) {
    }
  }

  // Jobs that reach the message thread through this dispatcher come from RPC clients
  // (CLI / MCP) or from the worker commands they started: the window uses the flag
  // to tell an agent's edit from the human's.
  Session::MainThreadDispatcher remoteDispatcher() {
    return [this, inner = dispatcher_.asFunction()](const std::function<void()>& job) {
      inner([this, &job] {
        ++remoteDepth_;
        struct Leave {
          int& depth;
          ~Leave() { --depth; }
        } leave{remoteDepth_};
        job();
      });
    };
  }

  // The UI's own commands (ui.screenshot, ...): core and engine cannot depend on the
  // UI, so they are not found by file name like the other families. Needs context_.
  void registerWindowCommands() {
    registerUiCommands(*registry_, UiCommandHooks{[this] { return ensureWindow(); }});
    registerPianoRollDebugCommands(*registry_, uiContext());
  }

  void registerHostCommands() {
    {
      CommandSpec spec;
      spec.name = "host.status";
      spec.summary = "Instance name, pid, port, version, uptime and the open project";
      spec.params = schema::none();
      spec.examples = {"maxdaw host status"};
      registry_->add(std::move(spec), [this](CommandContext& context, const json&) {
        const Session& session = context.session();
        const auto uptime = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - startedAt_);
        json project = {{"name", session.project().name}, {"dirty", session.isDirty()}};
        project["dir"] = session.hasDirectory() ? json(files::toUtf8(session.directory())) : json(nullptr);
        return json{{"instance", options_.instance}, {"pid", currentProcessId()},     {"port", server_ ? server_->port() : 0},
                    {"version", kVersion},           {"headless", options_.headless}, {"window", isWindowVisible()},
                    {"uptimeSec", uptime.count()},   {"project", project}};
      });
    }
    {
      CommandSpec spec;
      spec.name = "host.showWindow";
      spec.summary = "Open the MaxDaw window on this host (also if it was started headless)";
      spec.details =
          "Lets a human see and fine-tune the project an agent is working on, live. Closing that window "
          "hides it again; the host keeps running. 'maxdaw host start --gui' does this when the host is up.";
      spec.params = schema::none();
      spec.examples = {"maxdaw host.showWindow", "maxdaw host start --gui"};
      registry_->add(std::move(spec), [this](CommandContext&, const json&) {
        showWindow();
        return json{{"window", isWindowVisible()}};
      });
    }
    {
      CommandSpec spec;
      spec.name = "host.hideWindow";
      spec.summary = "Hide the MaxDaw window; the host keeps running";
      spec.params = schema::none();
      spec.examples = {"maxdaw host.hideWindow"};
      registry_->add(std::move(spec), [this](CommandContext&, const json&) {
        hideWindow();
        return json{{"window", isWindowVisible()}};
      });
    }
    {
      CommandSpec spec;
      spec.name = "host.quit";
      spec.summary = "Shut the host down; a modified project needs save=true or discard=true";
      spec.details = "'maxdaw host stop [--save|--discard]' calls this and waits for the process to end.";
      spec.params = schema::object({
          schema::boolean("save", "Save the project first (it must have a directory)").def(false),
          schema::boolean("discard", "Drop unsaved changes").def(false),
      });
      spec.allowInBatch = false;
      spec.examples = {"maxdaw host stop", "maxdaw host stop --save", "maxdaw host.quit --discard"};
      registry_->add(std::move(spec), [](CommandContext& context, const json& params) {
        Session& session = context.session();
        if (params.at("save").get<bool>()) session.save();
        const bool discarded = session.isDirty();
        if (discarded && !params.at("discard").get<bool>())
          throw CommandError(errc::state, "The project has unsaved changes; quitting would lose them",
                             "Save first (project.save, or host stop --save), or pass discard=true (host stop --discard).");
        // quit() only posts a message: this command's response is written before
        // the RPC server is stopped in shutdown().
        juce::JUCEApplicationBase::quit();
        json result = {{"quitting", true}};
        if (discarded) result["discardedUnsavedChanges"] = true;
        return result;
      });
    }
  }

  void reportStartupFailure(const std::string& message) {
    juce::Logger::writeToLog("maxdaw-host failed to start: " + juce::String::fromUTF8(message.c_str()));
    try {
      files::createDirectories(instancesDirectory());
      files::writeTextAtomic(startupErrorFile(options_.instance), message + "\n");
    } catch (const std::exception&) {
      // Nowhere left to report to.
    }
  }

  HostOptions options_;
  MessageThreadDispatcher dispatcher_;
  // Shared secret between the RPC server and the discovery file.
  const std::string token_ = RpcServer::generateToken();
  std::unique_ptr<juce::InterProcessLock> instanceLock_;
  std::unique_ptr<Session> session_;
  std::unique_ptr<Engine> engine_;
  std::unique_ptr<CommandRegistry> registry_;
  std::unique_ptr<CommandContext> context_;
  std::unique_ptr<CommandContext> windowContext_;  // message thread only
  std::unique_ptr<RpcServer> server_;
  std::unique_ptr<juce::DocumentWindow> window_;
  std::chrono::steady_clock::time_point startedAt_ = std::chrono::steady_clock::now();
  bool ownsInstanceFile_ = false;
  int remoteDepth_ = 0;  // message thread only
};

}  // namespace maxdaw

START_JUCE_APPLICATION(maxdaw::HostApplication)
