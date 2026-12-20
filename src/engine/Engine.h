#pragma once

#include <memory>

#include "core/commands/CommandRegistry.h"
#include "core/commands/Services.h"
#include "core/session/Session.h"

namespace maxdaw {

// The audio engine as the rest of the program sees it: one object the host
// creates next to the Session, which implements EngineServices for commands.
//
// The engine is assembled from modules, and this class is only the frame that
// holds them, so the owners of different modules never edit the same file:
//
//   module     factory (EngineModules.h)   defined in                     service
//   plugins    createPluginModule          plugins/PluginModule.cpp       plugins()
//   devices    createDeviceModule          io/DeviceModule.cpp            devices()
//   transport  createTransportModule       io/TransportModule.cpp         transport()
//   render     createRenderModule          render/RenderModule.cpp        renderer()
//
// Each factory file starts as a stub returning nullptr ("not available in this
// build"); the module's owner replaces it with one that returns the real object.
// Modules are created in the order above and destroyed in reverse, and a factory
// may use the modules created before it (engine.plugins(), ...).
//
// Commands: put a family in commands/<Family>Commands.cpp defining
//   void register<Family>Commands(CommandRegistry& registry, Engine& engine);
// It is found by file name (see src/engine/CMakeLists.txt); nothing else to edit.
// Inside its own module's commands the concrete type is known, e.g.
//   auto& host = static_cast<PluginHost&>(*engine.plugins());
class Engine final : public EngineServices {
 public:
  // The session must outlive the engine.
  explicit Engine(Session& session);
  ~Engine() override;
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // Adds the engine's commands to `registry`. Call once, after registerCoreCommands.
  void registerCommands(CommandRegistry& registry);

  PluginService* plugins() override { return plugins_.get(); }
  TransportService* transport() override { return transport_.get(); }
  RenderService* renderer() override { return renderer_.get(); }
  DeviceService* devices() override { return devices_.get(); }

  Session& session() { return session_; }

 private:
  Session& session_;
  std::unique_ptr<PluginService> plugins_;
  std::unique_ptr<DeviceService> devices_;
  std::unique_ptr<TransportService> transport_;
  std::unique_ptr<RenderService> renderer_;
};

}  // namespace maxdaw
