#include "engine/EngineModules.h"

namespace maxdaw {

// Stub: the render module is not built yet. Its owner replaces this function with one
// that returns the module's RenderService implementation.
std::unique_ptr<RenderService> createRenderModule(Engine&) { return nullptr; }

}  // namespace maxdaw
