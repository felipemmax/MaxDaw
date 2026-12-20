#include "engine/EngineModules.h"

namespace maxdaw {

// Stub: the devices module is not built yet. Its owner replaces this function with one
// that returns the module's DeviceService implementation.
std::unique_ptr<DeviceService> createDeviceModule(Engine&) { return nullptr; }

}  // namespace maxdaw
