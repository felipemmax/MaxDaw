# Third-party dependencies, fetched once into <repo>/.deps and shared by every
# build directory (each build directory still has its own object files).

# Must be set before include(FetchContent), which otherwise defaults it to <build>/_deps.
if(NOT DEFINED FETCHCONTENT_BASE_DIR)
  set(FETCHCONTENT_BASE_DIR "${CMAKE_SOURCE_DIR}/.deps" CACHE PATH "Shared download directory for dependencies")
endif()

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

set(MAXDAW_JUCE_TAG 8.0.15)
set(MAXDAW_JSON_TAG v3.12.0)
set(MAXDAW_CATCH2_TAG v3.16.1)

# maxdaw_fetch(<name> <git url> <tag>)
#
# Downloads on first use, then writes a stamp. When the stamp exists the source
# directory is used as-is (FETCHCONTENT_SOURCE_DIR_<NAME>), so configuring a second
# build directory neither touches the network nor the shared checkout. That is what
# makes it safe for several build directories to configure at the same time.
function(maxdaw_fetch name url tag)
  string(TOUPPER "${name}" upper)
  set(source_dir "${FETCHCONTENT_BASE_DIR}/${name}-src")
  set(stamp "${FETCHCONTENT_BASE_DIR}/${name}-${tag}.stamp")

  if(EXISTS "${stamp}" AND NOT FETCHCONTENT_SOURCE_DIR_${upper})
    set(FETCHCONTENT_SOURCE_DIR_${upper} "${source_dir}")
  endif()

  FetchContent_Declare(${name}
    GIT_REPOSITORY "${url}"
    GIT_TAG "${tag}"
    GIT_SHALLOW TRUE
    GIT_PROGRESS TRUE
    SOURCE_DIR "${source_dir}"
    BINARY_DIR "${CMAKE_BINARY_DIR}/_deps/${name}-build"
    SYSTEM
    EXCLUDE_FROM_ALL)

  if(NOT EXISTS "${stamp}")
    # First population: serialise against other configure runs sharing .deps.
    file(MAKE_DIRECTORY "${FETCHCONTENT_BASE_DIR}")
    file(LOCK "${FETCHCONTENT_BASE_DIR}" DIRECTORY GUARD FUNCTION TIMEOUT 1800)
  endif()

  FetchContent_MakeAvailable(${name})

  if(NOT EXISTS "${stamp}" AND NOT FETCHCONTENT_SOURCE_DIR_${upper})
    file(WRITE "${stamp}" "${url} ${tag}\n")
  endif()

  set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

# --- nlohmann_json -----------------------------------------------------------
set(JSON_BuildTests OFF CACHE INTERNAL "")
set(JSON_Install OFF CACHE INTERNAL "")
maxdaw_fetch(nlohmann_json https://github.com/nlohmann/json.git ${MAXDAW_JSON_TAG})

# --- JUCE --------------------------------------------------------------------
set(JUCE_BUILD_EXTRAS OFF CACHE INTERNAL "")
set(JUCE_BUILD_EXAMPLES OFF CACHE INTERNAL "")
set(JUCE_ENABLE_MODULE_SOURCE_GROUPS OFF CACHE INTERNAL "")
maxdaw_fetch(juce https://github.com/juce-framework/JUCE.git ${MAXDAW_JUCE_TAG})

# --- Catch2 ------------------------------------------------------------------
if(MAXDAW_BUILD_TESTS)
  set(CATCH_INSTALL_DOCS OFF CACHE INTERNAL "")
  set(CATCH_INSTALL_EXTRAS OFF CACHE INTERNAL "")
  maxdaw_fetch(catch2 https://github.com/catchorg/Catch2.git ${MAXDAW_CATCH2_TAG})
  list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()
