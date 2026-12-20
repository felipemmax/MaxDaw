#include "engine/Engine.h"

#include "engine/EngineModules.h"

namespace maxdaw {

// Generated from commands/*Commands.cpp (see src/engine/CMakeLists.txt).
void registerEngineCommandFamilies(CommandRegistry& registry, Engine& engine);

Engine::Engine(Session& session) : session_(session) {
  plugins_ = createPluginModule(*this);
  devices_ = createDeviceModule(*this);
  transport_ = createTransportModule(*this);
  renderer_ = createRenderModule(*this);
}

Engine::~Engine() {
  renderer_.reset();
  transport_.reset();
  devices_.reset();
  plugins_.reset();
}

void Engine::registerCommands(CommandRegistry& registry) { registerEngineCommandFamilies(registry, *this); }

}  // namespace maxdaw
