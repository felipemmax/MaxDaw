#include "engine/Engine.h"
#include "engine/EngineModules.h"
#include "engine/io/Transport.h"
#include "engine/render/Renderer.h"

namespace maxdaw {

std::unique_ptr<RenderService> createRenderModule(Engine& engine) {
  auto* instances = dynamic_cast<PluginInstances*>(engine.plugins());
  // createTransportModule is the only producer of Engine::transport(), so the type is known.
  auto* transport = static_cast<Transport*>(engine.transport());
  return std::make_unique<Renderer>(engine.session(), instances, transport);
}

}  // namespace maxdaw
