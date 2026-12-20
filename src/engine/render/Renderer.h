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
// Settling: sample players load samples on background threads and can report ready
// too early. When the project uses a third-party plugin the render waits `settleSec`
// (default 0.5 s) of wall-clock time after switching to non-realtime mode, then
// processes the same length of silence before the range starts. Built-in-only
// projects do neither. Raise settleSec when the first notes of a render are missing.
class Renderer final : public RenderService {
 public:
  // `instances` and `transport` may be nullptr.
  Renderer(Session& session, PluginInstances* instances, Transport* transport);

  // --- RenderService --------------------------------------------------------------------
  // Options are the params of the `render` command; all are optional.
  json render(const json& options) override;

  // The `analyze` command: {"file"} or {"track", "start"?, "end"?}, plus optional
  // "spectrogram" / "waveform" image paths.
  json analyze(const json& options);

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
    std::vector<std::string> warnings;
    double startBeat = 0;
    double endBeat = 0;
    int latencySamples = 0;
  };
  Product run(const Setup& setup);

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
