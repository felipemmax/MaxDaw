# Catch2 test executables. Each globs its directory; add a .cpp and it is picked up.
include(Catch)

# maxdaw_add_tests(<target> <dir> <ctest prefix> <libs...>)
function(maxdaw_add_tests target dir prefix)
  maxdaw_glob_sources(sources "${CMAKE_CURRENT_SOURCE_DIR}/${dir}")
  add_executable(${target} ${sources})
  maxdaw_configure_target(${target})
  target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
  target_link_libraries(${target} PRIVATE ${ARGN} Catch2::Catch2WithMain)
  # PRE_TEST: tests are listed when ctest runs, not as a build step.
  catch_discover_tests(${target}
    TEST_PREFIX "${prefix}."
    DISCOVERY_MODE PRE_TEST
    PROPERTIES TIMEOUT 120)
endfunction()

maxdaw_add_tests(maxdaw_core_tests core core maxdaw_core maxdaw_juce_base)
if(TARGET maxdaw-open)
  add_dependencies(maxdaw_core_tests maxdaw-open)  # the tests of saving look for the launcher next to them
endif()
maxdaw_add_tests(maxdaw_engine_tests engine engine maxdaw_engine)
# ui clicks through the real window, which is never shown.
maxdaw_add_tests(maxdaw_ui_tests ui ui maxdaw_ui)
target_sources(maxdaw_ui_tests PRIVATE core/TestEnvironment.cpp)  # away from the user's data and git configuration

# e2e drives the real binaries, so they must be built first. Every test case uses
# its own instance name and data directory, so they can run in parallel.
maxdaw_add_tests(maxdaw_e2e_tests e2e e2e maxdaw_core maxdaw_juce_base)
add_dependencies(maxdaw_e2e_tests maxdaw maxdaw-host)
target_compile_definitions(maxdaw_e2e_tests PRIVATE
  MAXDAW_BIN_DIR="${MAXDAW_BIN_DIR}"
  MAXDAW_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
