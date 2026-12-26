#include "core/commands/Schema.h"
#include "engine/Engine.h"
#include "engine/io/DeviceHub.h"
#include "engine/io/Transport.h"

namespace maxdaw {

void registerDeviceCommands(CommandRegistry& registry, Engine& engine) {
  if (engine.devices() == nullptr) return;

  {
    CommandSpec spec;
    spec.name = "device.audio.list";
    spec.summary = "Audio device types and their output devices, and what is open now";
    spec.params = schema::none();
    spec.examples = {"maxdaw device.audio.list"};
    registry.add(std::move(spec), [&engine](CommandContext&, const json&) { return deviceHub(engine).listAudio(); });
  }
  {
    CommandSpec spec;
    spec.name = "device.audio.set";
    spec.summary = "Choose the audio output device, sample rate and buffer size";
    spec.details =
        "Only the params you pass change; the choice is remembered in <data>/devices.json. output \"none\" closes "
        "the device: the transport then runs on a silent internal clock. When the device cannot be opened the "
        "previous one is restored. Offline render never needs a device.";
    spec.params = schema::object({
        schema::str("type", "Device type from device.audio.list, e.g. 'Windows Audio'"),
        schema::str("output", "Output device name from device.audio.list, or 'none'"),
        schema::num("sampleRate", "Sample rate in Hz").min(8000).max(384000),
        schema::integer("bufferSize", "Buffer size in samples").min(16).max(16384),
    });
    spec.examples = {"maxdaw device.audio.set --output \"Speakers (Realtek(R) Audio)\" --bufferSize 256",
                     "maxdaw device.audio.set --output none"};
    spec.lockedByExport = true;
    registry.add(std::move(spec), [&engine](CommandContext&, const json& params) {
      if (params.empty())
        throw CommandError(errc::invalid, "device.audio.set: nothing to change",
                           "Pass at least one of: type, output, sampleRate, bufferSize.");
      const json status = deviceHub(engine).configureAudio(params);
      // The playback graph follows the device's sample rate.
      if (engine.transport() != nullptr) transportOf(engine).pump();
      return status;
    });
  }
  {
    CommandSpec spec;
    spec.name = "device.audio.status";
    spec.summary = "The open audio device: name, sample rate, buffer size, latency, dropouts";
    spec.details =
        "clock: device (audible), internal (no device, silent realtime clock) or idle (nothing has needed "
        "realtime audio yet; the device opens on the first transport.play or midi.send).";
    spec.params = schema::none();
    spec.examples = {"maxdaw device.audio.status"};
    registry.add(std::move(spec),
                 [&engine](CommandContext&, const json&) { return deviceHub(engine).audioDeviceStatus(); });
  }
  {
    CommandSpec spec;
    spec.name = "device.midi.list";
    spec.summary = "MIDI inputs: connected or not, enabled or not, recent activity";
    spec.details =
        "Enabled inputs feed the instruments of armed tracks, whether or not the transport is running. Inputs "
        "are opened together with the audio device (first transport.play, midi.send or a visible window). "
        "lastMessageMsAgo: milliseconds since the open input last sent a note/controller (null: nothing yet); "
        "active: one arrived in the last 300 ms.";
    spec.params = schema::none();
    spec.examples = {"maxdaw device.midi.list"};
    registry.add(std::move(spec), [&engine](CommandContext&, const json&) {
      return json{{"inputs", deviceHub(engine).listMidi()}};
    });
  }
  {
    CommandSpec spec;
    spec.name = "device.midi.set";
    spec.summary = "Enable or disable a MIDI input (all inputs are enabled by default)";
    spec.details =
        "The name is matched ignoring case; a unique part of it is enough. The choice is remembered, also for "
        "an input that is not plugged in right now.";
    spec.params = schema::object({
        schema::str("input", "Input name from device.midi.list, e.g. 'MPK mini Plus'").required().nonEmpty(),
        schema::boolean("enabled", "Whether the input feeds armed tracks").required(),
    });
    spec.examples = {"maxdaw device.midi.set --input \"MPK mini Plus\" --no-enabled"};
    spec.lockedByExport = true;
    registry.add(std::move(spec), [&engine](CommandContext&, const json& params) {
      return deviceHub(engine).setMidiInputEnabled(params.at("input").get<std::string>(),
                                                   params.at("enabled").get<bool>());
    });
  }
}

}  // namespace maxdaw
