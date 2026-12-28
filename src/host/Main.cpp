// maxdaw-host: owns the Session, the engine, the RPC server and (unless
// --headless) the window. One host = one open project.
//
//   maxdaw-host [--headless] [--instance <name>] [--project <dir>]
//       a client starts a host: this process is the instance, or ends (exit code 3) when
//       it is running already
//   maxdaw-host [--instance <name>] <project folder or project.json>
//   maxdaw-host
//       a human opens MaxDaw ("Open in MaxDaw.exe", MaxDaw-App.exe, a folder dropped on
//       it): the project comes up in the right window, maybe another host's
//       (OpenRequest.h), and a failure is shown in a message box
//   maxdaw-host --live
//       MaxDaw Live, the window in which the human follows the agents (ui/live/LiveWindow.h).
//       Nothing of a host is started: this process has a copy of itself show the window
//       (live::startWindow) and ends
//   ... --report <file>
//       with a project path: started by `maxdaw open`. No message box; the outcome is
//       written to <file> as JSON (HostConnection.h, openForHuman)

#include <chrono>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#if defined(_WIN32)
#include <windows.h>
#endif

#include <juce_gui_basics/juce_gui_basics.h>

#include "core/Version.h"
#include "core/commands/CoreCommands.h"
#include "core/commands/HumansProject.h"
#include "core/commands/Schema.h"
#include "core/live/HostLink.h"
#include "core/rpc/InstanceDiscovery.h"
#include "core/rpc/MessageThreadDispatcher.h"
#include "core/rpc/RpcServer.h"
#include "core/session/ProjectFolder.h"
#include "core/util/AppPaths.h"
#include "core/util/Files.h"
#include "engine/Engine.h"
#include "engine/plugins/PluginScanner.h"
#include "host/OpenRequest.h"
#include "host/Splash.h"
#include "ui/MainWindow.h"
#include "ui/commands/UiCommands.h"
#include "ui/live/LiveWindow.h"
#include "ui/pianoroll/PianoRollDebug.h"

namespace maxdaw {

namespace {

struct HostOptions {
  bool headless = false;
  std::string instance;
  std::string projectDir;
  bool byHuman = false;    // no client is waiting for this very process: see the top of this file
  std::string reportFile;  // --report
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
    else if (const auto file = valueOf("--report"))
      options.reportFile = *file;
    else if (!arg.startsWith("--") && options.projectDir.empty()) {
      options.projectDir = arg.unquoted().toStdString();
      options.byHuman = true;
    }
  }
  options.byHuman = (options.byHuman || args.isEmpty()) && !options.headless;
  options.instance = resolveInstanceName(instance);
  return options;
}

// The folder of the project a human chose: the folder itself, its project.json, or any
// other file in it.
std::filesystem::path chosenProject(const std::string& given) {
  std::error_code ec;
  const std::filesystem::path path = std::filesystem::absolute(files::fromUtf8(given), ec).lexically_normal();
  const std::filesystem::path directory = std::filesystem::is_directory(path, ec) ? path : path.parent_path();
  if (!std::filesystem::is_regular_file(directory / kProjectFileName, ec))
    throw CommandError(errc::notFound, "No project at " + files::toUtf8(path),
                       "A project is a directory containing project.json.");
  // "D:/Song/" and "D:/Song" are the same project; only the second has a name to show.
  return directory.has_filename() ? directory : directory.parent_path();
}

juce::String displayName(const std::filesystem::path& project) {
  const std::filesystem::path name = project.filename();
  return juce::String::fromUTF8(files::toUtf8(name.empty() ? project : name).c_str());
}

// What went wrong, for somebody who makes music. The technical reason goes below it.
juce::String plainReason(const CommandError& error) {
  if (error.code == errc::notFound) return "There is no MaxDaw project here (a folder with a file named project.json).";
  if (error.code == errc::invalid)
    return "The project cannot be read: its project.json is damaged, or a newer version of MaxDaw made it.";
  if (error.code == errc::io) return "Windows could not read the files of the project.";
  if (error.code == errc::connection || error.code == errc::timeout)
    return "MaxDaw is already running, but it does not answer. Wait a moment and try again. If that does not help, "
           "end maxdaw-host.exe or MaxDaw-App.exe in the Task Manager.";
  return "MaxDaw could not start.";
}

// Returns when the human has read it.
void showFailure(const juce::String& text) {
#if defined(_WIN32)
  // Not juce::NativeMessageBox: its task dialog comes up behind the other windows and can be
  // closed neither with Escape nor with its close button.
  MessageBoxW(nullptr, text.toWideCharPointer(), L"MaxDaw", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
#else
  juce::Logger::writeToLog(text);
#endif
}

}  // namespace

class HostApplication final : public juce::JUCEApplication, private Session::Listener {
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
    // The copy without a word: a human has found it in its folder, or in a list of Windows.
    if (getCommandLineParameterArray().contains("--live") || (live::isWindowProgram() && getCommandLineParameterArray().isEmpty())) {
      showLive();
      return;
    }
    // Plugin scanner children start in other directories: they must find the same data.
    exportAbsoluteDirectories();
    options_ = parseOptions(getCommandLineParameterArray());
    const juce::File program = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    rememberApp(files::fromUtf8(program.getFullPathName().toStdString()), options_.byHuman && options_.reportFile.empty());
    try {
      if (options_.byHuman && !becomesHost()) {
        quit();
        return;
      }
      start();
    } catch (const InstanceAlreadyRunning&) {
      // Not a failure worth a report: the client that spawned us talks to the other
      // host. The exit code alone tells it so, and no file is left behind.
      setApplicationReturnValue(kExitInstanceAlreadyRunning);
      quit();
    } catch (const CommandError& e) {
      startupFailed(e);
    } catch (const std::exception& e) {
      startupFailed(CommandError(errc::internal, e.what()));
    }
  }

  void shutdown() override {
    // Order matters: release RPC threads waiting for the message thread, then join
    // them, and only then tear down what their handlers use. comment.wait long-polls
    // on RPC threads and an export or an analysis can take minutes on one: end those
    // too, or joining them would wait for them.
    if (engine_ && engine_->renderer() != nullptr) engine_->renderer()->shutDown();
    if (session_) session_->commentFeed().shutdown();
    if (live_) live_->shutDown();
    dispatcher_.shutdown();
    if (server_) server_->stop();
    projectTimer_.stopTimer();
    if (ownsInstanceFile_) {
      // Where the project was saved last stays known (lastInstanceProject).
      publishProject();
      if (!session_ || !session_->hasDirectory()) removeInstanceProject(options_.instance, instancesDirectory());
      removeInstanceFile(options_.instance, instancesDirectory());
    }
    window_.reset();
    liveWindow_.reset();
    server_.reset();
    live_.reset();
    windowContext_.reset();
    context_.reset();
    registry_.reset();
    engine_.reset();
    session_.reset();
    instanceLock_.reset();
  }

  // The OS ends the session (log off, shut down) or the user quits from the system. Unsaved
  // work that a human has seen is asked about first, as with the window's close button, and
  // the quit waits for the answer, or for the human's export to end (Windows then shows
  // MaxDaw as blocking the shutdown). A host whose window was never opened has nobody to ask
  // and quits.
  void systemRequestedQuit() override {
    if (window_ != nullptr && deferQuit(*window_)) return;
    quit();
  }

 private:
  void showLive() {
    const bool automatic = getCommandLineParameterArray().contains("--automatic");
    try {
      if (live::isWindowProgram()) {
        const juce::File program = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
        liveWindow_ = createLiveWindow(program, automatic, [this] { quit(); });
      } else {
        live::showWindow(!automatic, /*sameEnvironment=*/true);
      }
    } catch (const CommandError& error) {
      setApplicationReturnValue(1);  // the live folder cannot be written: there is nothing to show either
      // Who clicked on the icon waits for a window.
      if (!automatic) showFailure("MaxDaw Live could not be opened.\n\nDetails: " + juce::String::fromUTF8(error.what()));
    }
    if (liveWindow_ == nullptr) quit();
  }

  // A human opened MaxDaw or a project: finds the window for it. False when another host
  // shows it; true when this process goes on to be a host, with options_.instance taken.
  bool becomesHost() {
    if (!isValidInstanceName(options_.instance))
      throw CommandError(errc::invalid, "Invalid instance name '" + options_.instance + "'");
    std::filesystem::path project;
    if (!options_.projectDir.empty()) {
      project = chosenProject(options_.projectDir);
      options_.projectDir = files::toUtf8(project);
    }
    showSplash();
    OpenTarget target = openForHuman(project, options_.instance);
    options_.instance = target.instance;
    instanceLock_ = std::move(target.lock);
    projectLock_ = std::move(target.projectLock);
    if (instanceLock_) return true;
    writeReport({{"instance", target.instance}, {"pid", target.pid}, {"started", false}});
    splash_.reset();
    return false;
  }

  void showSplash() {
    if (options_.headless || splash_) return;
    if (options_.projectDir.empty())
      splash_ = std::make_unique<Splash>("Starting MaxDaw...", "Version " + juce::String(kVersion));
    else
      splash_ = std::make_unique<Splash>("Opening " + displayName(files::fromUtf8(options_.projectDir)) + "...",
                                         "Loading the project and its plugins");
  }

  void start() {
    if (!isValidInstanceName(options_.instance))
      throw CommandError(errc::invalid, "Invalid instance name '" + options_.instance + "'");
    // One host per instance name (per data directory). The lock is held for the
    // life of the process, so two hosts started at the same moment cannot both win
    // and then overwrite each other's discovery file.
    if (!instanceLock_) instanceLock_ = takeInstance(options_.instance);
    if (!instanceLock_) throw InstanceAlreadyRunning{};
    // Loading the project below can take long: clients whose own host lost the race
    // for the lock wait for this one meanwhile, and so does whoever opens the same project.
    if (!options_.projectDir.empty()) {
      std::error_code ec;
      projectWillLoad(std::filesystem::absolute(files::fromUtf8(options_.projectDir), ec).lexically_normal());
    }
    writeStartingMarker(options_.instance, instancesDirectory());
    projectLock_.reset();  // the two files say it from now on
    std::error_code ec;
    std::filesystem::remove(startupErrorFile(options_.instance, instancesDirectory()), ec);
    showSplash();

    session_ = std::make_unique<Session>();
    session_->setMainThreadDispatcher(remoteDispatcher());
    session_->setMediaRootSource([] { return media::configuredRoot().path; });
    session_->addListener(this);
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

    live::HostLink::Hooks hooks;
    hooks.editor = [this] { return remoteDepth_ > 0 ? remoteCaller_ : CallerInfo{"human", windowContext_->caller().name}; };
    hooks.windowVisible = [this] { return isWindowVisible(); };
    hooks.hasSound = [] { return environmentVariable("MAXDAW_AUDIO") != "off"; };
    live_ = std::make_unique<live::HostLink>(*session_, *registry_, engine_->renderer(), options_.instance, std::move(hooks));

    server_ = std::make_unique<RpcServer>(
        token_, [this, run = makeCommandHandler(*registry_, *context_, remoteDispatcher())](const std::string& method, const json& params) {
          json result = live_->run(method, params, run);
          if (isFileCommand(method) || isListening(method)) afterRemoteUse(method, result);
          return result;
        });
    server_->start();
    startedAt_ = std::chrono::steady_clock::now();

    if (!options_.headless) showWindow();
    if (options_.byHuman) humanActed();
    if (splash_ && window_) splash_->activateAfterwards(window_->getWindowHandle());
    splash_.reset();

    publishProject();
    projectTimer_.startTimer(kProjectPollMs);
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
    writeReport({{"instance", info.name}, {"pid", info.pid}, {"started", true}});
  }

  struct PublishedProject {
    std::filesystem::path directory;
    std::string name;
    int number = 0;
    bool operator==(const PublishedProject&) const = default;
  };

  // Keeps <instance>.project true (InstanceDiscovery.h). Called after every command that
  // came over RPC, so the next process a client starts already sees it, and by a timer for
  // what the window does (and for a write that failed because somebody was reading).
  void publishProject() {
    if (!session_) return;
    publishProject({session_->directory(), session_->project().name, session_->projectNumber()});
  }

  bool publishProject(const PublishedProject& project) {
    if (publishedProject_ == project) return true;
    if (!writeInstanceProject(options_.instance, project.directory, project.name, instancesDirectory(), project.number)) return false;
    publishedProject_ = project;
    return true;
  }

  // --- Session::Listener -------------------------------------------------------
  // Loading keeps this thread busy, for minutes with large sample libraries. Whoever opens
  // the same project meanwhile must find it here and wait instead of opening it again, so
  // this write is tried until it succeeds (a reader is gone within moments).
  void projectWillLoad(const std::filesystem::path& directory) override {
    const int number = session_ ? session_->projectNumber() : 1;  // start() calls this before there is a session
    const PublishedProject next{directory, displayName(directory).toStdString(), number + 1};
    for (int attempt = 0; attempt < 50 && !publishProject(next); ++attempt)
      juce::Thread::sleep(5);
  }

  void projectLoadFailed(const std::filesystem::path&) override { publishProject(); }

  void projectChanged(const ChangeSet&, const Project&) override {
    // A new project in the window is news for the next call, before the timer comes round.
    if (publishedProject_ && publishedProject_->number != session_->projectNumber()) publishProject();
    if (remoteDepth_ == 0 || remoteCaller_.isHuman())
      humanActed();
    else
      updateHold();
  }

  // --- whose project is open (docs/ARCHITECTURE.md section 2) ----------------------
  // While the window is on screen, the project in it is the human's from the moment they did
  // something there: started or showed the window, opened or created a project in it, or edited,
  // saved, played or recorded it. Agents work in it, but do not take it away: Session::heldByHuman
  // refuses them project.new, project.open and project.save --dir of another folder, host.quit and
  // host.hideWindow. Closing the window ends it. A project without folder, track or change is nobody's: an agent may put
  // another one in its place, which is then the human's to go on with.
  void humanActed() {
    if (isWindowVisible()) inHumansWindow_ = true;
    updateHold();
  }

  void updateHold() {
    const bool used = session_->hasDirectory() || session_->isDirty() || !session_->project().tracks.empty();
    session_->setHeldByHuman(inHumansWindow_ && used && isWindowVisible());
  }

  // The session's listeners do not hear of a save or of playback, nor that a background command
  // of the window's was the human's: those of these names are asked about when they are done.
  static bool isFileCommand(std::string_view command) {
    return command == "project.save" || command == "project.reload" || command == "version.save" || command == "version.restore";
  }
  static bool isListening(std::string_view command) { return command == "transport.play" || command == "transport.record"; }

  // On the thread of an RPC connection.
  void afterRemoteUse(std::string_view command, const json& result) {
    try {
      remoteDispatcher()([&] {
        if (remoteCaller_.isHuman())
          humanActed();
        else if (window_ && isFileCommand(command))
          showAgentResult(*window_, result);
      });
    } catch (const CommandError&) {
      // This host is ending; the command was done all the same.
    }
  }

  // For `maxdaw open`. It removes the file when it stops waiting: then there is nobody to
  // tell, and std::fstream (in | out) does not create it again. Written in place: the client
  // reads it all the time, and a file that is open cannot be replaced.
  void writeReport(const json& outcome) {
    if (options_.reportFile.empty()) return;
    std::fstream file(files::fromUtf8(options_.reportFile), std::ios::in | std::ios::out | std::ios::binary);
    file << outcome.dump() << "\n";
  }

  // ---------------------------------------------------------------------------
  // UI PLUG-IN POINT. The whole GUI enters the host through createMainWindow; it is
  // not called until a window is wanted. Replace/extend createMainWindow in src/ui,
  // not this.
  // ---------------------------------------------------------------------------
  UiContext uiContext() {
    UiContext ui{*session_, *registry_, *windowContext_, *engine_, [this] { windowCloseRequested(); }};
    ui.remoteCommandRunning = [this] { return remoteDepth_ > 0; };
    ui.commandDone = [this](std::string_view command) {
      if (isFileCommand(command) || isListening(command)) humanActed();
    };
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
    updateHold();
  }

  void hideWindow() {
    if (window_) window_->setVisible(false);
    inHumansWindow_ = false;
    updateHold();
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
      inner([this, &job, caller = currentRpcCaller()] {
        ++remoteDepth_;
        remoteCaller_ = caller;
        struct Leave {
          int& depth;
          ~Leave() { --depth; }
        } leave{remoteDepth_};
        job();
        updateHold();  // a first save gives an agent's empty project its folder
        publishProject();
      });
    };
  }

  // The UI's own commands (ui.screenshot, ...): core and engine cannot depend on the
  // UI, so they are not found by file name like the other families. Needs context_.
  void registerWindowCommands() {
    registerUiCommands(*registry_, UiCommandHooks{[this] { return ensureWindow(); }});
    registerPianoRollDebugCommands(*registry_, uiContext());
  }

  // An export that runs refuses host.quit by itself (lockedByExport); one that waits does not
  // lock the project, and would be dropped without a word.
  static void requireNoHumanExport(const CommandContext& context) {
    const RenderService* renderer = context.engine() != nullptr ? context.engine()->renderer() : nullptr;
    if (renderer == nullptr || context.caller().isHuman()) return;
    for (const ExportStatus& waiting : renderer->waitingExports())
      if (waiting.byKind == "human")
        throw CommandError(errc::state,
                           "An export by " + (waiting.byName.empty() ? std::string("the human") : waiting.byName) +
                               " is waiting for its turn; quitting would drop it",
                           "Wait until it has ended (render.status), then try again.");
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
        json project = {{"name", session.project().name}, {"dirty", session.isDirty()}, {"tracks", session.project().tracks.size()}};
        project["dir"] = session.hasDirectory() ? json(files::toUtf8(session.directory())) : json(nullptr);
        return json{{"instance", options_.instance}, {"pid", currentProcessId()},     {"port", server_ ? server_->port() : 0},
                    {"version", kVersion},           {"headless", options_.headless}, {"window", isWindowVisible()},
                    {"uptimeSec", uptime.count()},   {"project", project}};
      });
    }
    {
      CommandSpec spec;
      spec.name = "host.list";
      spec.summary = "Every running host of this data directory and the project it has open";
      spec.details =
          "Returns [{instance, pid, project, dir, version}]; project and dir are null while that host's project "
          "has never been saved. 'maxdaw host list' gives the same without starting a host.";
      spec.params = schema::none();
      spec.examples = {"maxdaw host list"};
      registry_->add(std::move(spec), [](CommandContext&, const json&) { return describeInstances(instancesDirectory()); });
    }
    {
      CommandSpec spec;
      spec.name = "host.showWindow";
      spec.summary = "Open the MaxDaw window on this host (also if it was started headless)";
      spec.details =
          "Lets a human see and fine-tune the project an agent is working on, live. Closing that window asks "
          "about unsaved changes and hides it again; the host keeps running. 'maxdaw host start --gui' does "
          "this when the host is up. Once a human asked for it (a double-click on 'Open in MaxDaw.exe', 'maxdaw "
          "open'), or edited, saved, played or recorded the project in it, the project is theirs until they close it: agents "
          "work in it, but opening another one in its place, hiding the window or stopping this host is E_STATE.";
      spec.params = schema::none();
      spec.examples = {"maxdaw host.showWindow", "maxdaw host start --gui"};
      registry_->add(std::move(spec), [this](CommandContext& context, const json&) {
        showWindow();
        if (context.caller().isHuman()) humanActed();
        return json{{"window", isWindowVisible()}};
      });
    }
    {
      CommandSpec spec;
      spec.name = "host.hideWindow";
      spec.summary = "Hide the MaxDaw window; the host keeps running";
      spec.details = "E_STATE for an agent while the human works on the project in it: they close it themselves.";
      spec.params = schema::none();
      spec.examples = {"maxdaw host.hideWindow"};
      registry_->add(std::move(spec), [this](CommandContext& context, const json&) {
        if (isHeldFrom(context))
          throw CommandError(errc::state, humanHasItOpen(context.session()) + "; hiding the window would take it away from them",
                             "Leave it open: they close it when they are done. You go on without it.");
        hideWindow();
        return json{{"window", isWindowVisible()}};
      });
    }
    {
      CommandSpec spec;
      spec.name = "host.quit";
      spec.summary = "Shut the host down; a modified project needs save=true or discard=true";
      spec.details =
          "'maxdaw host stop [--save [--overwrite]|--discard]' calls this and waits for the process to end. E_STATE for "
          "an agent while the human works on the project in this host's window, which would close: leave it running, and "
          "save with project.save. Also while an export of the human's waits for its turn (render.status).";
      spec.params = schema::object({
          schema::boolean("save", "Save the project first (it must have a directory)").def(false),
          schema::boolean("discard", "Drop unsaved changes, and close the window a human works in").def(false),
          schema::boolean("overwrite", "With save: replace a project.json that another program has changed meanwhile").def(false),
      });
      spec.allowInBatch = false;
      spec.lockedByExport = true;
      spec.examples = {"maxdaw host stop", "maxdaw host stop --save", "maxdaw host.quit --discard"};
      registry_->add(std::move(spec), [](CommandContext& context, const json& params) {
        Session& session = context.session();
        if (isHeldFrom(context) && !params.at("discard").get<bool>())
          throw CommandError(errc::state, humanHasItOpen(session) + "; stopping it would close their window",
                             "Leave it running: project.save saves your work, and they go on. discard=true (host stop --discard) stops it "
                             "all the same, without what is not saved: only when they said so.");
        requireNoHumanExport(context);
        if (params.at("save").get<bool>()) session.save({}, {.overwrite = params.at("overwrite").get<bool>()});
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

  // Tells whoever started this process why it cannot go on, then ends it.
  void startupFailed(const CommandError& error) {
    const std::string message = error.what();
    juce::Logger::writeToLog("maxdaw-host failed to start: " + juce::String::fromUTF8(message.c_str()));
    splash_.reset();
    setApplicationReturnValue(1);
    if (options_.reportFile.empty() && !options_.byHuman) {
      // Before the instance is given up: whoever takes it next removes the file.
      try {
        files::createDirectories(instancesDirectory());
        files::writeTextAtomic(startupErrorFile(options_.instance, instancesDirectory()), message + "\n");
      } catch (const std::exception&) {
        // Nowhere left to report to.
      }
    }
    if (instanceLock_) {
      removeInstanceProject(options_.instance, instancesDirectory());
      removeStartingMarker(options_.instance, instancesDirectory());
      // A message box can stay open for hours: the instance is free from now on.
      instanceLock_.reset();
    }
    if (!options_.reportFile.empty()) {
      writeReport({{"error", error.toJson()}});
    } else if (options_.byHuman) {
      juce::String text = plainReason(error);
      if (!options_.projectDir.empty())
        text << "\n\n" << juce::String(files::fromUtf8(options_.projectDir).make_preferred().wstring().c_str());
      text << "\n\nDetails: " << juce::String::fromUTF8(message.c_str());
      showFailure(text);
    }
    quit();
  }

  static constexpr int kProjectPollMs = 500;

  HostOptions options_;
  MessageThreadDispatcher dispatcher_;
  // Shared secret between the RPC server and the discovery file.
  const std::string token_ = RpcServer::generateToken();
  std::unique_ptr<juce::InterProcessLock> instanceLock_;
  std::unique_ptr<juce::InterProcessLock> projectLock_;  // OpenTarget::projectLock
  std::unique_ptr<Splash> splash_;
  std::unique_ptr<Session> session_;
  std::unique_ptr<Engine> engine_;
  std::unique_ptr<CommandRegistry> registry_;
  std::unique_ptr<CommandContext> context_;
  std::unique_ptr<CommandContext> windowContext_;  // message thread only
  std::unique_ptr<live::HostLink> live_;  // tells MaxDaw Live what goes on here
  std::unique_ptr<juce::DocumentWindow> liveWindow_;  // --live: this process is that window
  std::unique_ptr<RpcServer> server_;
  std::unique_ptr<juce::DocumentWindow> window_;
  std::chrono::steady_clock::time_point startedAt_ = std::chrono::steady_clock::now();
  bool ownsInstanceFile_ = false;
  std::optional<PublishedProject> publishedProject_;  // what <instance>.project says
  juce::TimedCallback projectTimer_{[this] { publishProject(); }};
  // Message thread only.
  int remoteDepth_ = 0;
  CallerInfo remoteCaller_;      // of the job that is running while remoteDepth_ > 0
  bool inHumansWindow_ = false;  // see humanActed
};

}  // namespace maxdaw

START_JUCE_APPLICATION(maxdaw::HostApplication)
