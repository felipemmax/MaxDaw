#include "engine/EngineModules.h"

namespace maxdaw {

// Stub: the plugins module is not built yet. Its owner replaces this function with one
// that returns the module's PluginService implementation.
std::unique_ptr<PluginService> createPluginModule(Engine&) { return nullptr; }

}  // namespace maxdaw
