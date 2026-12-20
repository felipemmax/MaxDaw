#pragma once

// Engine capabilities as seen from core. Declared here, implemented in
// src/engine, so core commands (and core tests) never include engine headers.
//
// One header per service in services/, so the owner of one engine module extends
// its interface without touching the others; this file only gathers them.
//
// These interfaces are deliberately small: they hold what code OUTSIDE the engine
// needs to ask of it. Engine commands (plugin.*, transport.*, render, device.*)
// live in src/engine/commands and use the concrete engine classes directly; add a
// method to a service only when core, the UI or another module needs it too.

#include "core/commands/services/DeviceService.h"
#include "core/commands/services/PluginService.h"
#include "core/commands/services/RenderService.h"
#include "core/commands/services/TransportService.h"

namespace maxdaw {

// Handed to commands through CommandContext::engine(). nullptr in pure-core tests
// and in tools that have no engine. An accessor returns nullptr when that part of
// the engine is not available in this process.
struct EngineServices {
  virtual ~EngineServices() = default;
  virtual PluginService* plugins() = 0;
  virtual TransportService* transport() = 0;
  virtual RenderService* renderer() = 0;
  virtual DeviceService* devices() = 0;
};

}  // namespace maxdaw
