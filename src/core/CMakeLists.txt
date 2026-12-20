# maxdaw_core: project model, session, command registry, RPC. No engine, no GUI.
maxdaw_glob_sources(MAXDAW_CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}")

# registerCoreCommands: one call per commands/<Family>Commands.cpp (see CoreCommands.h).
maxdaw_generate_command_list(MAXDAW_CORE_COMMAND_LIST
  "${CMAKE_CURRENT_SOURCE_DIR}/commands" registerCoreCommands
  "CommandRegistry& registry" "registry"
  "core/commands/CoreCommands.h")

add_library(maxdaw_core STATIC ${MAXDAW_CORE_SOURCES} ${MAXDAW_CORE_COMMAND_LIST})
maxdaw_configure_target(maxdaw_core)

# Headers are included as "core/<dir>/<File>.h" from anywhere in the tree.
target_include_directories(maxdaw_core PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(maxdaw_core PUBLIC MAXDAW_VERSION="${PROJECT_VERSION}")

# Uses juce_core, juce_audio_basics and juce_events. Only their compile requirements
# are taken here; the executable links maxdaw_juce_base (thin clients) or
# maxdaw_juce_full (via maxdaw_engine). See cmake/MaxDawTargets.cmake.
target_link_libraries(maxdaw_core PUBLIC
  nlohmann_json::nlohmann_json
  $<COMPILE_ONLY:maxdaw_juce_base>)
