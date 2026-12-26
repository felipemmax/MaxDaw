# maxdaw-open.exe: the small program copied into every project folder as "Open in
# MaxDaw.exe" (core/session/ProjectFolder.h). Windows only. Plain Win32: juce_add_gui_app is
# used for the icon and version resources alone, no JUCE module is linked.
if(NOT WIN32)
  return()
endif()

maxdaw_glob_sources(MAXDAW_LAUNCHER_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}")

juce_add_gui_app(maxdaw-open
  PRODUCT_NAME "Open in MaxDaw"
  VERSION "${PROJECT_VERSION}"
  COMPANY_NAME "MaxDaw"
  ICON_BIG "${CMAKE_SOURCE_DIR}/assets/icon.png")

target_sources(maxdaw-open PRIVATE ${MAXDAW_LAUNCHER_SOURCES})
maxdaw_configure_target(maxdaw-open)
target_include_directories(maxdaw-open PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(maxdaw-open PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

if(MSVC)
  # Copied away from the DLLs of the VC++ runtime: carries its own, whatever the rest does.
  set_property(TARGET maxdaw-open PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  target_link_options(maxdaw-open PRIVATE
    # It runs in folders whose content may come from a stranger, and Windows looks for DLLs
    # next to the program first: take them from System32 only.
    /DEPENDENTLOADFLAG:0x800
    /INCREMENTAL:NO /OPT:REF /OPT:ICF
    # The same source gives the same file, so saving a project after a rebuild does not
    # replace the copy in its folder; and no path of the build machine in it.
    /Brepro /PDBALTPATH:%_PDB%)
endif()

# The host copies it from its own directory when it saves a project.
add_dependencies(maxdaw-host maxdaw-open)

set_target_properties(maxdaw-open PROPERTIES
  OUTPUT_NAME "maxdaw-open"
  RUNTIME_OUTPUT_DIRECTORY "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${MAXDAW_BIN_DIR}")
