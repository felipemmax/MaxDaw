#pragma once

#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "core/commands/CommandContext.h"
#include "core/commands/services/RenderService.h"
#include "core/session/Session.h"
#include "engine/graph/AudioFilePool.h"
#include "engine/io/ProcessorPreparer.h"
#include "engine/plugins/PluginInstances.h"
#include "engine/render/OfflineRender.h"

namespace maxdaw {

class Engine;
class Transport;

// The render module: offline bounce of the project and measurement of the result.
//
// A render is a Worker job. On the message thread it takes a snapshot of the
// project, stops and parks realtime playback (Transport::beginOffline), switches
// every plugin to non-realtime mode at the render's sample rate and compiles an
// offline graph from the snapshot; the audio is then produced on the calling thread
// while the message thread stays live; finally the message thread hands the
// processors back to realtime. Edits made meanwhile do not affect the render and are
// compiled when it ends. Renders are serialised: a second one waits for the first.
//
// The live plugin instances are the ones rendered (a plugin's state cannot be cloned
// reliably), so every render starts by resetting them: equal projects give equal
// audio as long as the plugins themselves are deterministic, which the built-in ones
// are.
//
// Settle policy: sample players (BBC Symphony Orchestra, Kontakt, Komplete Kontrol)
// report ready while they still stream their samples in; notes played before then
// come out silent. Every non-bypassed third-party instrument on a track with MIDI
// clips must have been loaded for its settle time (PluginInstances::readiness: 12 s
// by default for VST3/VST2 instruments, 0 for built-in devices and effects; the
// instrument library's "settleSec" and a short table of known players override it).
// Before the range, the render processes silence, in non-realtime mode and at real-
// time pace, until the least settled one has had its time (at most 60 s), and
// reports the wall-clock seconds as waitedSec. The `settleSec` option replaces every
// such instrument's settle time for one call (0 = do not wait). Projects with any
// third-party plugin then get 0.5 s more silence as fast as it goes, for plugins
// that need a moment after the switch to non-realtime mode. Realtime playback needs
// none of this: the audio device runs the plugins all the time, playing or not.
//
// Progress (render and track analysis): "preparing plugins", "waiting for <plugin>
// to load: 5 of 12 s", "rendering 12 of 90 s", "analysing", "writing <file>".
//
// render() is an export (RenderService::exportStatus). From just before the project is
// copied until its last file is in place it is `active`, and the registry then refuses
// every command that would change what is heard (CommandSpec::lockedByExport); open plugin
// editors take no input either. A render waiting for its turn is not active yet
// (waitingExports). A recording in progress is stopped and its take committed first, so
// that the file has it. Files are written beside their targets and put in place together
// at the end (ExportFiles), so an export that fails or is cancelled changes nothing on disk.
class Renderer final : public RenderService {
 public:
  // `instances` and `transport` may be nullptr.
  Renderer(Session& session, PluginInstances* instances, Transport* transport);

  // --- RenderService --------------------------------------------------------------------
  // Options are the params of the `render` command; all are optional.
  json render(const json& options) override { return render(options, {}); }
  // Same, reporting progress to `progress` (from the calling thread). `caller` is who
  // exportStatus names.
  json render(const json& options, const RenderProgress& progress, const CallerInfo& caller = {});
  ExportStatus exportStatus() const override;
  std::vector<ExportStatus> waitingExports() const override;
  std::vector<ExportStatus> endedExports(std::uint64_t afterId) const override;
  bool cancelExport() override;
  bool cancelExport(std::uint64_t id) override;
  void shutDown() override { shuttingDown_.store(true); }
  void setMonitor(RenderMonitor* monitor) override { monitor_.store(monitor); }
  bool isBusy() const override { return !std::unique_lock<std::timed_mutex>(turn_, std::try_to_lock).owns_lock(); }

  // The `analyze` command: {"file"} or {"track", "start"?, "end"?}, plus optional
  // "spectrogram" / "waveform" image paths. An export that has to wait for it names `caller`.
  json analyze(const json& options, const RenderProgress& progress = {}, const CallerInfo& caller = {});

 private:
  struct Setup {
    std::optional<double> startBeat;
    std::optional<double> endBeat;
    std::optional<double> tailSec;
    std::optional<double> sampleRate;
    std::optional<double> settleSec;
    std::vector<std::string> stemTracks;  // ids; "*" = all
    std::shared_ptr<const Project> project;  // what to render; nullptr = the session's, when it starts
    // Optional: the mix as it is made (OfflineRenderInput::heard); `beat` is where its last sample is.
    std::function<void(double beat, const float* left, const float* right, int numSamples)> heard;
  };
  // What a setup means for a project. Throws E_STATE (nothing to render), E_NOT_FOUND (a
  // track), E_INVALID (longer than three hours).
  struct Range {
    double startBeat = 0;
    double endBeat = 0;
    double seconds = 0;
    double sampleRate = 48000;
    std::set<int> stems;  // track indices
  };
  static Range rangeOf(const Setup& setup, const Project& project);

  struct Product {
    OfflineRenderOutput audio;
    std::shared_ptr<const Project> project;
    std::filesystem::path projectDir;
    std::filesystem::path mediaDir;  // Session::mediaDirectory(): where exports go
    std::vector<std::string> trackIds;
    std::vector<json> trackExtras;  // per track: notes?, silentNotes?, tailSec?, soundingAtEnd?
    std::vector<std::string> warnings;
    double startBeat = 0;
    double endBeat = 0;
    int latencySamples = 0;
  };
  // `progress` gets 0..0.9 (preparing, settling, rendering); the caller reports the rest.
  // The caller holds the turn. `checkpoint` is called all along; what it throws ends the run.
  Product run(const Setup& setup, const RenderProgress& progress, const std::function<void()>& checkpoint);

  class ExportScope;
  json exportFiles(const json& options, const Setup& setup, const std::string& format, int bitDepth, ExportScope& scope);
  // Message thread: stops a recording in progress, which adds its take to the project.
  void finishRecording();
  bool cancelRunning();  // under statusMutex_
  std::string waitingText() const;  // "waiting for composer's export to end"
  void throwIfShuttingDown() const;

  Session& session_;
  PluginInstances* instances_ = nullptr;
  Transport* transport_ = nullptr;
  // Used only when there is no transport module to share them with.
  AudioFilePool ownFiles_;
  ProcessorPreparer ownPreparer_;
  mutable std::timed_mutex turn_;  // one render or track analysis at a time

  struct Waiting {
    ExportStatus status;
    std::chrono::steady_clock::time_point since;
  };
  mutable std::mutex statusMutex_;  // guards the members below
  ExportStatus status_;
  std::chrono::steady_clock::time_point startedAt_;
  bool finishing_ = false;  // the files are being put in place: too late to cancel
  std::uint64_t lastId_ = 0;
  std::vector<Waiting> waiting_;
  std::deque<ExportStatus> ended_;
  std::string turnHolder_;  // who has the turn: "composer's export", "another analysis of t1"
  std::atomic<bool> cancelRequested_{false};  // the running export
  std::atomic<bool> shuttingDown_{false};     // and everything else, for good
  std::atomic<RenderMonitor*> monitor_{nullptr};
};

// The render module of an engine. Throws CommandError E_UNSUPPORTED when it has none.
Renderer& rendererOf(Engine& engine);

}  // namespace maxdaw
