#include "core/commands/Schema.h"
#include "core/model/TempoMap.h"
#include "engine/Engine.h"
#include "engine/io/Transport.h"

namespace maxdaw {

void registerTransportCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.transport() == nullptr) return;

  {
    CommandSpec spec;
    spec.name = "transport.play";
    spec.summary = "Start realtime playback, from the current position or from a beat";
    spec.details =
        "Opens the audio device on first use. Without one (or with MAXDAW_AUDIO=off) the transport still runs, "
        "on an internal clock, and nothing is audible; device.audio.status tells which. With the loop enabled "
        "(loop.set) playback wraps at the loop end.";
    spec.params = schema::object({schema::num("from", "Beat to start at (default: where the transport is)").min(0)});
    spec.examples = {"maxdaw transport.play", "maxdaw transport.play --from 16"};
    registry.add(std::move(spec), [&engine](CommandContext&, const json& params) {
      Transport& transport = transportOf(engine);
      transport.playFrom(params.contains("from") ? std::optional<double>(params["from"].get<double>()) : std::nullopt);
      return transport.status();
    });
  }
  {
    CommandSpec spec;
    spec.name = "transport.stop";
    spec.summary = "Stop playback; a recording in progress becomes clips (one undo step)";
    spec.details =
        "The position stays where it stopped. When a recording ends, 'recorded' lists the clips it created "
        "([{track, clip, notes}]; empty when no MIDI arrived).";
    spec.params = schema::none();
    spec.examples = {"maxdaw transport.stop"};
    registry.add(std::move(spec), [&engine](CommandContext&, const json&) {
      Transport& transport = transportOf(engine);
      const bool wasRecording = transport.isRecording();
      const json committed = transport.stopAndCommit();
      json status = transport.status();
      if (wasRecording || !committed["recorded"].empty()) status["recorded"] = committed["recorded"];
      if (wasRecording && committed["recorded"].empty())
        status["note"] = "No MIDI arrived from the enabled inputs (device.midi.list), so nothing was recorded.";
      return status;
    });
  }
  {
    CommandSpec spec;
    spec.name = "transport.seek";
    spec.summary = "Move the playhead to a beat or to the start of a bar";
    spec.params = schema::object({schema::num("beat", "Quarter-note beat from project start").min(0),
                                  schema::integer("bar", "Bar number, 1-based").min(1)});
    spec.examples = {"maxdaw transport.seek --beat 8", "maxdaw transport.seek --bar 5"};
    registry.add(std::move(spec), [&engine](CommandContext& context, const json& params) {
      if (params.contains("beat") == params.contains("bar"))
        throw CommandError(errc::invalid, "transport.seek needs exactly one of 'beat' and 'bar'",
                           "Pass --beat 8 or --bar 3.");
      Transport& transport = transportOf(engine);
      const double beat = params.contains("beat") ? params["beat"].get<double>()
                                                  : barToBeat(context.project(), params["bar"].get<int>());
      transport.setPositionBeats(beat);
      return transport.status();
    });
  }
  {
    CommandSpec spec;
    spec.name = "transport.status";
    spec.summary = "Playing/recording state, position (beat, bar, seconds), tempo and loop";
    spec.details =
        "'audio' is device (audible), internal (no device: silent clock) or idle (not started yet). "
        "'warnings' lists what the playback graph had to leave out (missing audio files, plugins).";
    spec.params = schema::none();
    spec.examples = {"maxdaw transport.status"};
    registry.add(std::move(spec),
                 [&engine](CommandContext&, const json&) { return transportOf(engine).status(); });
  }
  {
    CommandSpec spec;
    spec.name = "transport.record";
    spec.summary = "Record live MIDI from the enabled inputs into the armed tracks";
    spec.details =
        "Plays from 'from' after a count-in (metronome forced on; the bars before the start are played). "
        "transport.stop ends the take and adds one MIDI clip per armed track, snapped out to bar lines, as "
        "ONE undo step. The loop is ignored while recording. Arm tracks with track.set --arm.";
    spec.params = schema::object({
        schema::num("from", "Beat where recording starts (default: where the transport is)").min(0),
        schema::integer("countInBars", "Bars of count-in before 'from' (default: the metronome.set value)").min(0).max(8),
    });
    spec.examples = {"maxdaw transport.record --from 0 --countInBars 1"};
    registry.add(std::move(spec), [&engine](CommandContext&, const json& params) {
      Transport& transport = transportOf(engine);
      transport.recordFrom(
          params.contains("from") ? std::optional<double>(params["from"].get<double>()) : std::nullopt,
          params.contains("countInBars") ? std::optional<int>(params["countInBars"].get<int>()) : std::nullopt);
      return transport.status();
    });
  }
  {
    CommandSpec spec;
    spec.name = "metronome.set";
    spec.summary = "Turn the click on or off and set its level and the record count-in";
    spec.details = "The click is realtime only: it is never part of a render. Without params it reports the settings.";
    spec.params = schema::object({
        schema::boolean("enabled", "Click during playback"),
        schema::num("volumeDb", "Click level in dB").min(-60).max(6),
        schema::integer("countInBars", "Bars of count-in before a recording starts").min(0).max(8),
    });
    spec.examples = {"maxdaw metronome.set --enabled", "maxdaw metronome.set --no-enabled --countInBars 2"};
    registry.add(std::move(spec), [&engine](CommandContext&, const json& params) {
      Transport& transport = transportOf(engine);
      Transport::MetronomeSettings settings = transport.metronome();
      if (params.contains("enabled")) settings.enabled = params["enabled"].get<bool>();
      if (params.contains("volumeDb")) settings.volumeDb = params["volumeDb"].get<double>();
      if (params.contains("countInBars")) settings.countInBars = params["countInBars"].get<int>();
      transport.setMetronome(settings);
      const auto& now = transport.metronome();
      return json{{"enabled", now.enabled}, {"volumeDb", now.volumeDb}, {"countInBars", now.countInBars}};
    });
  }
}

}  // namespace maxdaw
