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

void registerAnalyzeCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.renderer() == nullptr) return;

  CommandSpec spec;
  spec.name = "analyze";
  spec.summary = "Measure an audio file, or one track of the project, without listening";
  spec.details =
      "Pass a file, or a track (rendered offline on its own, post-fader, for the range). Result: durationSec, "
      "peakDb, truePeakDb, rmsDb, crestDb, lufs, dcOffset, clipping, silent, silence{leadingSec,trailingSec,"
      "regions} (below -60 dBFS), loudness{stepSec,lufs[]} over time (at most 64 points, or one every "
      "loudnessStepSec), spectrum{subDb,bassDb,lowMidDb,midDb,highMidDb,highDb: dB relative to the total; "
      "bandRmsDb{sub,bass,lowMid,mid,highMid,high}: absolute RMS dBFS of each band; centroidHz} (bands 20-60, "
      "60-250, 250-500, 500-2k, 2k-6k, 6k-20k Hz, on (L+R)/2), stereo{correlation,width,balanceDb}. A track "
      "also gets notes (in the range), silentNotes (notes played alone that made no sound), activeSec and "
      "activeRmsDb (the level while it plays, not averaged over its rests), warnings. The PNGs (1200x400, "
      "labelled axes) are for a vision model. A track is rendered like the render command does, waiting for "
      "freshly loaded sample players (waitedSec; settleSec overrides the wait).";
  spec.params = schema::object({
      schema::path("file", "Audio file to measure (WAV, AIFF, FLAC, OGG, MP3)"),
      schema::str("track", "Track id to render and measure instead of a file"),
      schema::num("start", "With track: first beat of the range (default 0)").min(0),
      schema::num("end", "With track: end beat of the range (default: end of the last clip)").moreThan(0),
      schema::num("tailSec", "With track: fixed tail in seconds (default: until silence)").min(0).max(600),
      schema::num("settleSec", "With track: seconds third-party instruments must have been loaded first (as render)")
          .min(0)
          .max(60),
      schema::num("loudnessStepSec", "Fixed step of the loudness curve in seconds, e.g. 1 (default: at most 64 points)")
          .min(0.1)
          .max(60),
      schema::path("spectrogram", "Write a spectrogram to this PNG file"),
      schema::path("waveform", "Write a waveform to this PNG file"),
  });
  spec.thread = CommandThread::Worker;
  spec.examples = {"maxdaw analyze --file renders/Demo.wav --spectrogram demo.png",
                   "maxdaw analyze --track t2 --start 0 --end 16"};
  registry.add(std::move(spec), [&engine](CommandContext& context, const json& params) {
    return rendererOf(engine).analyze(params, progressOf(context), context.caller());
  });
}

}  // namespace maxdaw
