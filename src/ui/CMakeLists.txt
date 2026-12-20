# maxdaw_ui: JUCE components (juce_gui_basics, juce_gui_extra via maxdaw_juce_full).
maxdaw_glob_sources(MAXDAW_UI_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(maxdaw_ui STATIC ${MAXDAW_UI_SOURCES})
maxdaw_configure_target(maxdaw_ui)

target_link_libraries(maxdaw_ui PUBLIC maxdaw_engine)
