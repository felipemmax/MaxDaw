#include "engine/Engine.h"
#include "engine/EngineModules.h"
#include "engine/io/Transport.h"

namespace maxdaw {

std::unique_ptr<TransportService> createTransportModule(Engine& engine) {
  // The plugin module's service object also implements PluginInstances (see
  // PluginInstances.h); without a plugin module tracks play their audio clips only.
  auto* instances = dynamic_cast<PluginInstances*>(engine.plugins());
  // createDeviceModule is the only producer of Engine::devices(), so the type is known.
  auto* devices = static_cast<DeviceHub*>(engine.devices());
  return std::make_unique<Transport>(engine.session(), instances, devices);
}

}  // namespace maxdaw
