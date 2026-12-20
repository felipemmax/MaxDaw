# maxdaw.exe: thin CLI / MCP client. Links only maxdaw_core + the base JUCE modules.
maxdaw_glob_sources(MAXDAW_CLI_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}")

juce_add_console_app(maxdaw
  PRODUCT_NAME "maxdaw"
  VERSION "${PROJECT_VERSION}"
  COMPANY_NAME "MaxDaw")

target_sources(maxdaw PRIVATE ${MAXDAW_CLI_SOURCES})
maxdaw_configure_target(maxdaw)
target_include_directories(maxdaw PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(maxdaw PRIVATE maxdaw_core maxdaw_juce_base)

set_target_properties(maxdaw PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${MAXDAW_BIN_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${MAXDAW_BIN_DIR}")
