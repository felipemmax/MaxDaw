#include "core/commands/Schema.h"
#include "engine/Engine.h"
#include "engine/io/Transport.h"

namespace maxdaw {

void registerMidiLiveCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.transport() == nullptr) return;

  {
    CommandSpec spec;
    spec.name = "midi.send";
    spec.summary = "Play one note on a track's instrument now (audition)";
    spec.details =
        "Realtime, not recorded and not part of the project: the piano-roll keys use it, and an agent can use "
        "it to let a human hear a sound. Works with the transport stopped.";
    spec.params = schema::object({
        schema::str("track", "Track id, e.g. t1").required(),
        schema::integer("pitch", "MIDI note number, C4 = 60").required().min(0).max(127),
        schema::integer("velocity", "1..127").min(1).max(127).def(100),
        schema::num("durationMs", "How long the note is held").min(1).max(60000).def(500),
    });
    spec.examples = {"maxdaw midi.send --track t1 --pitch 60", "maxdaw midi.send --track t1 --pitch 67 --durationMs 2000"};
    spec.lockedByExport = true;
    registry.add(std::move(spec), [&engine](CommandContext&, const json& params) {
      const std::string track = params.at("track").get<std::string>();
      const int pitch = params.at("pitch").get<int>();
      transportOf(engine).sendNote(track, pitch, params.at("velocity").get<int>(), params.at("durationMs").get<double>());
      return json{{"track", track}, {"pitch", pitch}};
    });
  }
  {
    CommandSpec spec;
    spec.name = "midi.panic";
    spec.summary = "All notes off on every instrument (stuck notes)";
    spec.params = schema::none();
    spec.examples = {"maxdaw midi.panic"};
    registry.add(std::move(spec), [&engine](CommandContext&, const json&) {
      transportOf(engine).panic();
      return json{{"panic", true}};
    });
  }
}

}  // namespace maxdaw
