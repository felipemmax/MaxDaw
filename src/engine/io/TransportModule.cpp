#include "engine/EngineModules.h"

namespace maxdaw {

// Stub: the transport module is not built yet. Its owner replaces this function with one
// that returns the module's TransportService implementation.
std::unique_ptr<TransportService> createTransportModule(Engine&) { return nullptr; }

}  // namespace maxdaw
