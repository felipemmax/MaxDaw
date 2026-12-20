#pragma once

#include <memory>
#include <vector>

#include "engine/devices/BuiltinDevice.h"

// Internal to src/engine/devices: one factory per device file. Everything else
// goes through builtinDevices() / createBuiltinDevice() in BuiltinDevice.h.

namespace maxdaw::devices {

std::vector<Program> synthPrograms();
std::vector<Program> drumPrograms();

std::unique_ptr<BuiltinDevice> createSynthDevice();
std::unique_ptr<BuiltinDevice> createDrumsDevice();
std::unique_ptr<BuiltinDevice> createSamplerDevice();
std::unique_ptr<BuiltinDevice> createGainDevice();
std::unique_ptr<BuiltinDevice> createEqDevice();
std::unique_ptr<BuiltinDevice> createCompressorDevice();
std::unique_ptr<BuiltinDevice> createLimiterDevice();
std::unique_ptr<BuiltinDevice> createReverbDevice();
std::unique_ptr<BuiltinDevice> createDelayDevice();
std::unique_ptr<BuiltinDevice> createChorusDevice();

// GM percussion notes builtin:drums responds to, with the piece each one plays.
struct DrumNote {
  int note;
  const char* name;
};
const std::vector<DrumNote>& drumNotes();

}  // namespace maxdaw::devices
