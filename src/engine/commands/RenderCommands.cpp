#include "core/commands/Schema.h"
#include "engine/Engine.h"
#include "engine/render/Renderer.h"

namespace maxdaw {

namespace {

// The caller's progress (clamped, never throwing), or nothing when nobody listens.
RenderProgress progressOf(const CommandContext& context) {
  if (!context.progressSink()) return {};
  return [&context](double fraction, const std::string& message) { context.progress(fraction, message); };
}

}  // namespace

void registerRenderCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.renderer() == nullptr) return;

  CommandSpec spec;
  spec.name = "render";
  spec.summary = "Bounce the project to an audio file, offline, and measure the result";
  spec.details =
      "Faster than realtime, deterministic, no audio device needed; realtime playback stops while it runs. "
      "Default range: project start to the end of the last clip, plus a tail that ends once the mix has stayed "
      "below -60 dBFS for 0.25 s (the level the silence analysis uses; 0.05 s of it is kept, faded out), at "
      "most 30 s: tailTruncated=true and a warning naming the tracks still sounding when it hit 30 s. tailSec "
      "fixes the tail instead. Plugin latency is compensated. Default file: <project>/renders/<name>.wav (a "
      "temp folder for an unsaved project); it is overwritten.\n"
      "Result: file, durationSec, peakDb, truePeakDb, rmsDb, crestDb, lufs (integrated, BS.1770), dcOffset, "
      "clipping, silent, silence{leadingSec,trailingSec,regions}, loudness{stepSec,lufs[]}, "
      "spectrum{subDb..highDb: share of the energy per band, bandRmsDb{sub..high}: absolute band levels, "
      "centroidHz}, stereo{correlation,width,balanceDb}, perTrack{id:{peakDb, rmsDb (over the whole render), "
      "activeSec, activeRmsDb (over the part where the track sounds, above -60 dBFS), silent, notes? (MIDI notes "
      "in the range), silentNotes?, tailSec? (how long it sounded after the range), soundingAtEnd?}} "
      "(post-fader), stems{id:file}, warnings, waitedSec.\n"
      "warnings name what could not be played: plugins that did not load, a track with notes that rendered "
      "silent (no patch loaded, samples still loading), notes played alone that made no sound (outside the "
      "loaded patch's range, CC1/CC11 at 0), a tail cut at 30 s.\n"
      "Sample players (BBC Symphony Orchestra, Kontakt, ...) stream their samples in for a while after loading: "
      "the render first processes silence until every third-party instrument has been loaded for its settle time "
      "(12 s by default, 0 for built-in devices and effects; an instrument.save settleSec overrides it) and "
      "reports that wait as waitedSec. plugin.slots shows settlingSec for instruments still settling. Progress "
      "(waiting, rendering, writing) goes to the caller as it happens.";
  spec.params = schema::object({
      schema::path("file", "Output file (default: <project>/renders/<name>.<format>)"),
      schema::num("start", "First beat of the range (default 0)").min(0),
      schema::num("end", "End beat of the range (default: end of the last clip)").moreThan(0),
      schema::array("tracks", "Also write these tracks as stems, one file each, post-fader; [\"*\"] = all")
          .items(json{{"type", "string"}}),
      schema::num("tailSec", "Fixed tail after the range in seconds (default: until silence, at most 30)").min(0).max(600),
      schema::str("format", "File format (default: from the file extension, else wav)").oneOf({"wav", "flac"}),
      schema::integer("bitDepth", "16 or 24; 32 = float (WAV only)").min(16).max(32).def(24),
      schema::num("sampleRate", "Render sample rate in Hz (default: the project's)").min(8000).max(384000),
      schema::boolean("normalize", "Scale the mix (and stems, by the same gain) to peak at normalizePeakDb")
          .def(false),
      schema::num("normalizePeakDb", "Peak level for normalize, in dBFS").min(-60).max(0).def(-1),
      schema::boolean("analyze", "Include the measurements (false: just durationSec, peakDb, perTrack)").def(true),
      schema::path("spectrogram", "Also write a spectrogram of the mix to this PNG file (1200x400)"),
      schema::path("waveform", "Also write a waveform of the mix to this PNG file (1200x400)"),
      schema::num("loudnessStepSec", "Fixed step of the loudness curve in seconds, e.g. 1 (default: at most 64 points)")
          .min(0.1)
          .max(60),
      schema::num("settleSec",
                  "Seconds every third-party instrument must have been loaded before the range is rendered, "
                  "replacing each one's own settle time for this call (0 = do not wait)")
          .min(0)
          .max(60),
  });
  spec.thread = CommandThread::Worker;
  spec.examples = {"maxdaw render", "maxdaw render --file mix.wav --start 0 --end 32 --spectrogram mix.png",
                   "maxdaw render --tracks '[\"*\"]' --format flac --normalize"};
  registry.add(std::move(spec), [&engine](CommandContext& context, const json& params) {
    return rendererOf(engine).render(params, progressOf(context));
  });
}

}  // namespace maxdaw
