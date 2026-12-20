cmake_minimum_required(VERSION 3.27)

project(MaxDaw VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

# Every executable (and the DLLs it needs) lands in <build>/bin.
set(MAXDAW_BIN_DIR "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${MAXDAW_BIN_DIR}")
foreach(cfg IN ITEMS DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${cfg} "${MAXDAW_BIN_DIR}")
endforeach()

option(MAXDAW_BUILD_TESTS "Build the Catch2 test executables" ON)
option(MAXDAW_WARNINGS_AS_ERRORS "Treat warnings in MaxDaw code as errors" OFF)

include(cmake/MaxDawDependencies.cmake)
include(cmake/MaxDawTargets.cmake)

add_subdirectory(src/core)
add_subdirectory(src/engine)
add_subdirectory(src/ui)
add_subdirectory(src/host)
add_subdirectory(src/cli)

if(MAXDAW_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
