cmake_minimum_required(VERSION 3.27)

project(MaxDaw VERSION 0.4.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

# Every executable (and the DLLs it needs) lands in <build>/bin. Another folder leaves programs
# alone that somebody is working with.
set(MAXDAW_BIN_DIR "${CMAKE_BINARY_DIR}/bin" CACHE PATH "Where the programs are written")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${MAXDAW_BIN_DIR}")
foreach(cfg IN ITEMS DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${cfg} "${MAXDAW_BIN_DIR}")
endforeach()

option(MAXDAW_BUILD_TESTS "Build the Catch2 test executables" ON)
option(MAXDAW_WARNINGS_AS_ERRORS "Treat warnings in MaxDaw code as errors" OFF)
option(MAXDAW_STATIC_RUNTIME "Link the MSVC runtime statically (portable release binaries)" OFF)

# Must be set before any target exists, dependencies included.
if(MAXDAW_STATIC_RUNTIME)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# VST2 hosting (wired up in cmake/MaxDawTargets.cmake). The VST2 interface headers
# come from FST, fetched like the other dependencies, unless MAXDAW_VST2_SDK_DIR names
# a folder with Steinberg's own pluginterfaces/vst2.x headers, which then wins. The
# directory can also come from the environment variable of that name at the first
# configure (scripts/build.ps1 passes no -D options).
if(WIN32)
  set(maxdaw_vst2_default ON)
else()
  set(maxdaw_vst2_default OFF)
endif()
option(MAXDAW_VST2 "Host VST2 plugins (interface headers from FST unless MAXDAW_VST2_SDK_DIR is set)" ${maxdaw_vst2_default})
set(MAXDAW_VST2_SDK_DIR "$ENV{MAXDAW_VST2_SDK_DIR}" CACHE PATH
    "Folder containing Steinberg's pluginterfaces/vst2.x/aeffect.h and aeffectx.h, used instead of FST; empty = FST")

include(cmake/MaxDawDependencies.cmake)
include(cmake/MaxDawTargets.cmake)

add_subdirectory(src/core)
add_subdirectory(src/engine)
add_subdirectory(src/ui)
add_subdirectory(src/host)
add_subdirectory(src/launcher)
add_subdirectory(src/cli)

if(MAXDAW_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
