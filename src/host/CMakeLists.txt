# maxdaw-host.exe: owns the session, engine, RPC server and the (optional) window.
maxdaw_glob_sources(MAXDAW_HOST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}")

juce_add_gui_app(maxdaw-host
  PRODUCT_NAME "maxdaw-host"
  VERSION "${PROJECT_VERSION}"
  COMPANY_NAME "MaxDaw"
  BUNDLE_ID "org.maxdaw.host"
  ICON_BIG "${CMAKE_SOURCE_DIR}/assets/icon.png")

target_sources(maxdaw-host PRIVATE ${MAXDAW_HOST_SOURCES})
maxdaw_configure_target(maxdaw-host)
target_link_libraries(maxdaw-host PRIVATE maxdaw_ui)

# juce_add_gui_app points the output at <target>_artefacts; we want <build>/bin.
set_target_properties(maxdaw-host PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${MAXDAW_BIN_DIR}")
