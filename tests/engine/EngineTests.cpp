#include <catch2/catch_test_macros.hpp>

#include "core/commands/CoreCommands.h"
#include "engine/Engine.h"

using namespace maxdaw;

TEST_CASE("the engine plugs into a session and a command context", "[engine]") {
  Session session;
  Engine engine(session);
  CommandRegistry registry;
  registerCoreCommands(registry);
  const std::size_t coreCommands = registry.names().size();
  engine.registerCommands(registry);
  CHECK(registry.names().size() > coreCommands);
  // Engine command families are picked up by file name (commands/StatusCommands.cpp).
  REQUIRE(registry.find("engine.status") != nullptr);

  CommandContext context(session, registry, &engine);
  CHECK(context.engine() == &engine);
  CHECK(&context.requireEngine() == &engine);
  CHECK(&engine.session() == &session);

  // Core commands keep working with an engine attached.
  CHECK(registry.run(context, "track.add", {{"name", "Piano"}})["id"] == "t1");

  // Every module reports whether it is built in; a missing one is simply nullptr.
  const json status = registry.run(context, "engine.status", json::object());
  CHECK(status["plugins"] == (engine.plugins() != nullptr));
  CHECK(status["transport"] == (engine.transport() != nullptr));
  CHECK(status["render"] == (engine.renderer() != nullptr));
  CHECK(status["devices"] == (engine.devices() != nullptr));
}
