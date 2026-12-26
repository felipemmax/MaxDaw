#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#include "core/commands/CommandError.h"
#include "core/commands/Schema.h"
#include "core/util/Text.h"
#include "engine/Engine.h"
#include "engine/render/Renderer.h"

namespace maxdaw {

namespace {

// The caller's progress (clamped, never throwing), or nothing when nobody listens.
RenderProgress progressOf(const CommandContext& context) {
  if (!context.progressSink()) return {};
  return [&context](double fraction, const std::string& message) { context.progress(fraction, message); };
}

int percentOf(const ExportStatus& status) { return static_cast<int>(std::floor(status.fraction * 100.0)); }

double round1(double value) { return std::round(value * 10.0) / 10.0; }

json statusJson(const ExportStatus& status) {
  json out = {{"active", status.active}};
  if (status.id == 0) return out;
  out["id"] = status.id;
  if (!status.ref.empty()) out["ref"] = status.ref;
  out["percent"] = percentOf(status);
  if (status.active) out["message"] = status.cancelling ? "cancelling" : status.message;
  out["file"] = status.file;
  out["by"] = status.byName;
  out["byKind"] = status.byKind;
  out["elapsedSec"] = round1(status.elapsedSec);
  if (status.outcome.empty()) return out;
  out["outcome"] = status.outcome;
  if (!status.error.empty() && status.outcome == "failed") out["error"] = status.error;
  if (status.result != nullptr) out["durationSec"] = status.result->value("durationSec", 0.0);
  return out;
}

std::string statusText(const ExportStatus& status) {
  if (status.id == 0) return "Nothing has been exported since this host started.";
  // It has no file yet while it prepares, and never gets one when that fails.
  const std::string by = status.byName.empty() ? std::string() : " by " + status.byName;
  const std::string what = (status.file.empty() ? std::string("An export") : "The export of " + status.file) + by;
  const std::string took = text::formatNumber(round1(status.elapsedSec)) + " s";
  if (status.active)
    return (status.file.empty() ? what + " is running" : "Exporting " + status.file + by) + ": " + std::to_string(percentOf(status)) +
           "%, " + (status.cancelling ? std::string("cancelling") : status.message) + " (" + took + " so far)";
  if (status.outcome == "done")
    return "Exported " + status.file + by + " in " + took +
           (status.result != nullptr ? " (" + text::formatNumber(round1(status.result->value("durationSec", 0.0))) + " s of audio)"
                                     : std::string());
  if (status.outcome == "cancelled") return what + " was cancelled after " + took;
  return what + " failed: " + status.error;
}

json waitingJson(const ExportStatus& waiting) {
  json out = {{"id", waiting.id},
              {"by", waiting.byName},
              {"byKind", waiting.byKind},
              {"message", waiting.cancelling ? "cancelling" : waiting.message},
              {"elapsedSec", round1(waiting.elapsedSec)}};
  if (!waiting.ref.empty()) out["ref"] = waiting.ref;
  return out;
}

std::string waitingText(const ExportStatus& waiting) {
  return "Export " + std::to_string(waiting.id) + (waiting.byName.empty() ? std::string() : " by " + waiting.byName) + " is " +
         waiting.message + " (" + text::formatNumber(round1(waiting.elapsedSec)) + " s so far)";
}

// Which export render.cancel means. Throws E_STATE when that one does not run or wait, or
// when it is not clear.
ExportStatus exportToCancel(const RenderService& renderer, const json& params, const CallerInfo& caller) {
  std::vector<ExportStatus> exports = renderer.waitingExports();
  if (ExportStatus running = renderer.exportStatus(); running.active) exports.insert(exports.begin(), std::move(running));
  const auto find = [&](const auto& wanted) { return std::find_if(exports.begin(), exports.end(), wanted); };
  const std::string hint = "render.status shows the exports that run or wait, and how the last one ended.";

  if (params.contains("id") || params.contains("ref")) {
    const auto id = params.value("id", std::uint64_t{0});
    const auto ref = params.value("ref", std::string());
    const auto named = find([&](const ExportStatus& one) { return (id == 0 || one.id == id) && (ref.empty() || one.ref == ref); });
    if (named != exports.end()) return *named;
    throw CommandError(errc::state, "That export is not running or waiting (any more)", hint);
  }
  if (exports.empty()) throw CommandError(errc::state, "No export is running", hint);
  const auto own = find([&](const ExportStatus& one) { return one.byKind == caller.kind && one.byName == caller.name; });
  if (own != exports.end()) return *own;
  if (exports.front().active || exports.size() == 1) return exports.front();
  throw CommandError(errc::state, std::to_string(exports.size()) + " exports are waiting for their turn, none of them yours",
                     "Say which one: render.status lists their ids; pass --id.");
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
      "fixes the tail instead. Plugin latency is compensated.\n"
      "Default file: renders/<project name>.wav in the project's media folder (media.info; <project>/renders without "
      "one; a temp folder for an unsaved project). A file of that name is replaced once the new one is complete; "
      "keepPrevious moves it to history/<name> <date it was written>.wav in the media folder first (stems too) and "
      "returns it as previous.\n"
      "While it runs the project is locked for everybody: commands that change the project, a plugin or the "
      "transport fail with E_STATE; reads, comments and saving work, and a second render waits. render.status "
      "tells how far it is, render.cancel stops it (this command then fails with E_CANCELLED and no file is "
      "written). A recording in progress is stopped first and its take kept, so the file has it.\n"
      "Result: file, durationSec, peakDb, truePeakDb, rmsDb, crestDb, lufs (integrated, BS.1770), dcOffset, "
      "clipping, silent, silence{leadingSec,trailingSec,regions}, loudness{stepSec,lufs[]}, "
      "spectrum{subDb..highDb: share of the energy per band, bandRmsDb{sub..high}: absolute band levels, "
      "centroidHz}, stereo{correlation,width,balanceDb}, perTrack{id:{peakDb, rmsDb (over the whole render), "
      "activeSec, activeRmsDb (over the part where the track sounds, above -60 dBFS), silent, notes? (MIDI notes "
      "in the range), silentNotes?, tailSec? (how long it sounded after the range), soundingAtEnd?}} "
      "(post-fader), stems{id:file}, previous?, warnings, waitedSec.\n"
      "warnings name what could not be played: plugins that did not load, a track with notes that rendered "
      "silent (no patch loaded, samples still loading), notes played alone that made no sound (outside the "
      "loaded patch's range, CC1/CC11 at 0), a tail cut at 30 s.\n"
      "Sample players (BBC Symphony Orchestra, Kontakt, ...) stream their samples in for a while after loading: "
      "the render first processes silence until every third-party instrument has been loaded for its settle time "
      "(12 s by default, 0 for built-in devices and effects; an instrument.save settleSec overrides it) and "
      "reports that wait as waitedSec. plugin.slots shows settlingSec for instruments still settling. Progress "
      "(waiting, rendering, writing) goes to the caller as it happens.";
  spec.params = schema::object({
      schema::path("file", "Output file (default: renders/<project name>.<format> in the media folder)"),
      schema::boolean("keepPrevious", "Move the file this export replaces to the media folder's history/ first").def(false),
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
      schema::str("ref", "Your own name for this export, so that render.cancel --ref stops this one and no other"),
  });
  spec.thread = CommandThread::Worker;
  spec.examples = {"maxdaw render", "maxdaw render --file mix.wav --start 0 --end 32 --spectrogram mix.png",
                   "maxdaw render --tracks '[\"*\"]' --format flac --normalize", "maxdaw render --keepPrevious"};
  registry.add(std::move(spec), [&engine](CommandContext& context, const json& params) {
    return rendererOf(engine).render(params, progressOf(context), context.caller());
  });

  {
    CommandSpec status;
    status.name = "render.status";
    status.summary = "How far the running export is, or how the last one ended";
    status.details =
        "Answers at once, also while an export runs: {active, id, percent, message, file, by, byKind, elapsedSec, "
        "text}, text being all of it in readable lines. Once it has ended: active=false, outcome (done, cancelled, "
        "failed), durationSec of the audio when done, error when failed. Without an id, nothing has been "
        "exported since this host started. waiting lists the exports that wait for another render or an analysis "
        "to end: {id, by, byKind, message, elapsedSec}; they do not lock the project yet.";
    status.params = schema::none();
    status.examples = {"maxdaw render.status", "maxdaw render.status --text"};
    registry.add(std::move(status), [&engine](CommandContext&, const json&) {
      const ExportStatus now = engine.renderer()->exportStatus();
      json out = statusJson(now);
      std::string text = statusText(now);
      for (const auto& waiting : engine.renderer()->waitingExports()) {
        out["waiting"].push_back(waitingJson(waiting));
        text += "\n" + waitingText(waiting);
      }
      out["text"] = text;
      return out;
    });
  }
  {
    CommandSpec cancel;
    cancel.name = "render.cancel";
    cancel.summary = "Stop an export that runs or waits; nothing is written";
    cancel.details =
        "Returns {cancelling, id, by} at once; the export stops within moments (render.status shows it), its render "
        "command fails with E_CANCELLED, and the file it would have replaced stays as it was. Without params it is "
        "your own export (the one started under your name), else the one that runs, else the only one that waits for "
        "its turn. E_STATE when there is none.";
    cancel.params = schema::object({
        schema::integer("id", "The export to stop: an id from render.status").min(1),
        schema::str("ref", "The export to stop: the ref its render was given"),
    });
    cancel.examples = {"maxdaw render.cancel", "maxdaw render.cancel --id 3"};
    registry.add(std::move(cancel), [&engine](CommandContext& context, const json& params) {
      RenderService& renderer = *engine.renderer();
      const ExportStatus target = exportToCancel(renderer, params, context.caller());
      if (!renderer.cancelExport(target.id))
        throw CommandError(errc::state, "The export is just finishing", "render.status shows how it ended.");
      return json{{"cancelling", true}, {"id", target.id}, {"by", target.byName}};
    });
  }
}

}  // namespace maxdaw
