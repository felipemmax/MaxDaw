# maxdaw_engine: plugin host, playback graph, devices, audio/MIDI I/O, rendering.
maxdaw_glob_sources(MAXDAW_ENGINE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}")

# registerEngineCommandFamilies: one call per commands/<Family>Commands.cpp (see Engine.h).
maxdaw_generate_command_list(MAXDAW_ENGINE_COMMAND_LIST
  "${CMAKE_CURRENT_SOURCE_DIR}/commands" registerEngineCommandFamilies
  "CommandRegistry& registry, Engine& engine" "registry, engine"
  "engine/Engine.h")

add_library(maxdaw_engine STATIC ${MAXDAW_ENGINE_SOURCES} ${MAXDAW_ENGINE_COMMAND_LIST})
maxdaw_configure_target(maxdaw_engine)

# maxdaw_juce_full carries juce_audio_processors, juce_audio_devices,
# juce_audio_formats, juce_audio_utils and juce_dsp (plus the GUI modules those
# depend on), with JUCE_PLUGINHOST_VST3=1.
target_link_libraries(maxdaw_engine PUBLIC maxdaw_core maxdaw_juce_full)
