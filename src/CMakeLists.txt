# First-party module graph:
#
#   core     <- term <- render
#   core     <- platform <- platform_os
#   core     <- config <- ui
#   app      -> config, term, render, platform_os, ui
#   popterm  -> app
#
# The graph is the layer contract: a module may only call downward. Headers
# are still included through the single src/ root (see cmake/TargetFlags.cmake),
# so this is enforced at link time rather than by include-directory sandboxing.

add_subdirectory(core)
add_subdirectory(term)
add_subdirectory(render)
add_subdirectory(platform)
add_subdirectory(app)
add_subdirectory(ui)

add_executable(popterm main.cpp)
target_link_libraries(popterm PRIVATE popterm_app popterm_flags)

# Keep the build-tree layout stable: packaging scripts, tools/bench-startup.sh
# and the README expect <build>/popterm[.app]. The executable now lives in
# src/, and CMake would otherwise place it under <build>/src/.
set_target_properties(popterm PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})

if(APPLE)
    set_target_properties(popterm PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST
            ${PROJECT_SOURCE_DIR}/packaging/macos/Info.plist.in
        MACOSX_BUNDLE_BUNDLE_NAME "popterm"
        MACOSX_BUNDLE_GUI_IDENTIFIER "dev.popterm"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
endif()
