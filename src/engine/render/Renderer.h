#pragma once

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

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
class Renderer final : public RenderService {
 public:
  // `instances` and `transport` may be nullptr.
  Renderer(Session& session, PluginInstances* instances, Transport* transport);

  // --- RenderService --------------------------------------------------------------------
  // Options are the params of the `render` command; all are optional.
  json render(const json& options) override { return render(options, {}); }
  // Same, reporting progress to `progress` (from the calling thread).
  json render(const json& options, const RenderProgress& progress);

  // The `analyze` command: {"file"} or {"track", "start"?, "end"?}, plus optional
  // "spectrogram" / "waveform" image paths.
  json analyze(const json& options, const RenderProgress& progress = {});

 private:
  struct Setup {
    std::optional<double> startBeat;
    std::optional<double> endBeat;
    std::optional<double> tailSec;
    std::optional<double> sampleRate;
    std::optional<double> settleSec;
    std::vector<std::string> stemTracks;  // ids; "*" = all
  };
  struct Product {
    OfflineRenderOutput audio;
    std::shared_ptr<const Project> project;
    std::filesystem::path projectDir;
    std::vector<std::string> trackIds;
    std::vector<json> trackExtras;  // per track: notes?, silentNotes?, tailSec?, soundingAtEnd?
    std::vector<std::string> warnings;
    double startBeat = 0;
    double endBeat = 0;
    int latencySamples = 0;
  };
  // `progress` gets 0..0.9 (preparing, settling, rendering); the caller reports the rest.
  Product run(const Setup& setup, const RenderProgress& progress);

  Session& session_;
  PluginInstances* instances_ = nullptr;
  Transport* transport_ = nullptr;
  // Used only when there is no transport module to share them with.
  AudioFilePool ownFiles_;
  ProcessorPreparer ownPreparer_;
  std::mutex renderMutex_;
};

// The render module of an engine. Throws CommandError E_UNSUPPORTED when it has none.
Renderer& rendererOf(Engine& engine);

}  // namespace maxdaw
