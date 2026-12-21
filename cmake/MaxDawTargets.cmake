# Shared target helpers and the two pre-built JUCE module libraries.
#
# JUCE modules are INTERFACE targets whose sources get compiled into every target
# that links them. To compile each module exactly once per build directory we wrap
# them in static libraries (the pattern documented in JUCE's CMake API):
#
#   maxdaw_juce_base  juce_core + juce_audio_basics + juce_events
#                     -> linked by the thin clients (maxdaw.exe, core tests)
#   maxdaw_juce_full  the base modules plus every audio/GUI module
#                     -> linked by maxdaw_engine and everything above it
#
# An executable must link exactly ONE of the two. maxdaw_core therefore only takes
# the *compile* requirements (include paths, definitions) of maxdaw_juce_base and
# leaves the choice of which JUCE library to link to the final executable.

# JUCE configuration shared by every translation unit that sees a JUCE header.
# (JUCE_DISPLAY_SPLASH_SCREEN is not set: JUCE 8 has no splash screen and only
# prints a build message when the flag is defined.)
add_library(maxdaw_juce_config INTERFACE)
target_compile_definitions(maxdaw_juce_config INTERFACE
  JUCE_PLUGINHOST_VST3=1
  JUCE_WEB_BROWSER=0
  JUCE_USE_CURL=0
  JUCE_STANDALONE_APPLICATION=1
  JUCE_STRICT_REFCOUNTEDPOINTER=1
  JUCE_REPORT_APP_USAGE=0)
if(MSVC)
  target_compile_definitions(maxdaw_juce_config INTERFACE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  target_compile_options(maxdaw_juce_config INTERFACE /utf-8)
endif()

# maxdaw_add_juce_library(<name> <juce modules...>)
function(maxdaw_add_juce_library name)
  add_library(${name} STATIC)
  target_link_libraries(${name} PRIVATE ${ARGN} PUBLIC maxdaw_juce_config)
  target_compile_definitions(${name} INTERFACE $<TARGET_PROPERTY:${name},COMPILE_DEFINITIONS>)
  target_include_directories(${name} SYSTEM INTERFACE $<TARGET_PROPERTY:${name},INCLUDE_DIRECTORIES>)
  set_target_properties(${name} PROPERTIES FOLDER "third-party" POSITION_INDEPENDENT_CODE ON)
  if(MSVC)
    target_compile_options(${name} PRIVATE /W0 /bigobj)
  endif()
endfunction()

set(MAXDAW_JUCE_BASE_MODULES
  juce::juce_core
  juce::juce_audio_basics
  juce::juce_events)

set(MAXDAW_JUCE_FULL_MODULES
  ${MAXDAW_JUCE_BASE_MODULES}
  juce::juce_data_structures
  juce::juce_graphics
  juce::juce_gui_basics
  juce::juce_gui_extra
  juce::juce_audio_devices
  juce::juce_audio_formats
  juce::juce_audio_processors
  juce::juce_audio_utils
  juce::juce_dsp)

maxdaw_add_juce_library(maxdaw_juce_base ${MAXDAW_JUCE_BASE_MODULES})
maxdaw_add_juce_library(maxdaw_juce_full ${MAXDAW_JUCE_FULL_MODULES})

# VST2 hosting (options MAXDAW_VST2 and MAXDAW_VST2_SDK_DIR, see CMakeLists.txt).
# JUCE includes the interface as <pluginterfaces/vst2.x/aeffect.h> and aeffectx.h in
# its plugin-hosting sources only; JUCE_PLUGINHOST_VST=1 then adds the "vst2" format
# to the plugin host and scanner (src/engine/plugins/PluginScanner.cpp). The headers
# are Steinberg's from MAXDAW_VST2_SDK_DIR when it is set, otherwise FST's (fetched in
# MaxDawDependencies.cmake) through the shim in third_party/vst2-fst-shim.
if(MAXDAW_VST2)
  if(MAXDAW_VST2_SDK_DIR)
    foreach(header aeffect.h aeffectx.h)
      if(NOT EXISTS "${MAXDAW_VST2_SDK_DIR}/pluginterfaces/vst2.x/${header}")
        message(FATAL_ERROR "MAXDAW_VST2_SDK_DIR=${MAXDAW_VST2_SDK_DIR} has no pluginterfaces/vst2.x/${header}")
      endif()
    endforeach()
    target_include_directories(maxdaw_juce_full PRIVATE "${MAXDAW_VST2_SDK_DIR}")
    message(STATUS "MaxDaw: VST2 hosting on (SDK headers from ${MAXDAW_VST2_SDK_DIR})")
  else()
    target_include_directories(maxdaw_juce_full PRIVATE "${CMAKE_SOURCE_DIR}/third_party/vst2-fst-shim" "${fst_SOURCE_DIR}")
    message(STATUS "MaxDaw: VST2 hosting on (FST ${MAXDAW_FST_TAG} headers)")
  endif()
  target_compile_definitions(maxdaw_juce_full PRIVATE JUCE_PLUGINHOST_VST=1)
else()
  message(STATUS "MaxDaw: VST2 hosting off (MAXDAW_VST2=OFF)")
endif()

# maxdaw_configure_target(<target>): language level + warning policy for our own code.
function(maxdaw_configure_target target)
  target_compile_features(${target} PUBLIC cxx_std_20)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8)
    if(MAXDAW_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE /WX)
    endif()
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    if(MAXDAW_WARNINGS_AS_ERRORS)
      target_compile_options(${target} PRIVATE -Werror)
    endif()
  endif()
endfunction()

# maxdaw_glob_sources(<out var> <dir>): every .h/.cpp below <dir>, re-globbed at
# build time, so adding a file never needs a CMake edit.
function(maxdaw_glob_sources out dir)
  file(GLOB_RECURSE found CONFIGURE_DEPENDS "${dir}/*.cpp" "${dir}/*.h")
  set(${out} ${found} PARENT_SCOPE)
endfunction()

# maxdaw_generate_command_list(<out var> <dir> <function> <params> <args> <includes...>)
#
# Command families register themselves by file name, so there is no central list
# for two contributors to collide on: every <dir>/<Stem>Commands.cpp must define
#   void register<Stem>Commands(<params>);     e.g. TrackCommands.cpp -> registerTrackCommands
# and this writes <build>/<function>.cpp defining `void <function>(<params>)`, which
# declares and calls each of them with <args>. The glob is re-checked on every build.
# (Static self-registration is not an option: these are static libraries, and the
# linker drops object files nothing refers to.)
function(maxdaw_generate_command_list out dir function params args)
  file(GLOB families CONFIGURE_DEPENDS "${dir}/*Commands.cpp")
  list(SORT families)
  set(includes "")
  foreach(header IN LISTS ARGN)
    string(APPEND includes "#include \"${header}\"\n")
  endforeach()
  set(declarations "")
  set(calls "")
  foreach(family IN LISTS families)
    get_filename_component(stem "${family}" NAME_WE)
    string(APPEND declarations "void register${stem}(${params});\n")
    string(APPEND calls "  register${stem}(${args});\n")
  endforeach()
  set(generated "${CMAKE_CURRENT_BINARY_DIR}/${function}.cpp")
  # Written only when the content changes, so an unchanged list rebuilds nothing.
  file(CONFIGURE OUTPUT "${generated}" @ONLY CONTENT
"// Generated by maxdaw_generate_command_list (cmake/MaxDawTargets.cmake). Do not edit.
${includes}
namespace maxdaw {

${declarations}
void ${function}(${params}) {
${calls}}

}  // namespace maxdaw
")
  set(${out} "${generated}" PARENT_SCOPE)
endfunction()
