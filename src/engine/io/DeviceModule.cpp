#include "core/util/AppPaths.h"
#include "engine/EngineModules.h"
#include "engine/io/DeviceHub.h"

namespace maxdaw {

// Settings are per user, not per project: <dataRoot>/devices.json.
std::unique_ptr<DeviceService> createDeviceModule(Engine&) {
  return std::make_unique<DeviceHub>(appDataDirectory() / "devices.json");
}

}  // namespace maxdaw
