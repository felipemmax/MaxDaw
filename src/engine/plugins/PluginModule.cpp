#include "core/commands/CommandError.h"
#include "engine/Engine.h"
#include "engine/EngineModules.h"
#include "engine/plugins/PluginHost.h"
#include "engine/plugins/PluginInstances.h"

namespace maxdaw {

std::unique_ptr<PluginService> createPluginModule(Engine& engine) { return std::make_unique<PluginHost>(engine.session()); }

PluginHost& pluginHost(Engine& engine) {
  // createPluginModule is the only producer of Engine::plugins(), so the type is known.
  auto* host = static_cast<PluginHost*>(engine.plugins());
  if (host == nullptr) throw CommandError(errc::unsupported, "This engine has no plugin module");
  return *host;
}

PluginInstances& pluginInstances(Engine& engine) { return pluginHost(engine); }

}  // namespace maxdaw
