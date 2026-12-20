#pragma once

#include <memory>

#include "core/commands/Services.h"

// The engine's module factories: one per module, each defined in a file of that
// module's own directory (see the table in Engine.h). A factory returns nullptr
// when its module is not available in this build.

namespace maxdaw {

class Engine;

std::unique_ptr<PluginService> createPluginModule(Engine& engine);        // plugins/PluginModule.cpp
std::unique_ptr<DeviceService> createDeviceModule(Engine& engine);        // io/DeviceModule.cpp
std::unique_ptr<TransportService> createTransportModule(Engine& engine);  // io/TransportModule.cpp
std::unique_ptr<RenderService> createRenderModule(Engine& engine);        // render/RenderModule.cpp

}  // namespace maxdaw
