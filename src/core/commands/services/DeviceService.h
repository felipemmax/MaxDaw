#pragma once

#include <string>
#include <vector>

#include "core/Json.h"

namespace maxdaw {

// Audio and MIDI hardware.
class DeviceService {
 public:
  virtual ~DeviceService() = default;
  // {"open": bool, "name", "sampleRate", "bufferSize", ...}; "open": false when headless.
  virtual json audioDeviceStatus() const = 0;
  virtual std::vector<std::string> midiInputNames() const = 0;
};

}  // namespace maxdaw
