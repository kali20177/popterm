# The application directory produces two libraries.
#
#   popterm_config  - Config, ConfigSchema, FontCatalog, ShellIntegration,
#                     SystemFonts and ThemeSelection.
#                     No SDL and no ImGui: settings logic and its tests live
#                     here.
#   popterm_app     - App, input routing, presentation and window controllers,
#                     TerminalSession and single-instance IPC.
#
# The split is what keeps the dependency graph acyclic: SettingsWindow (ui)
# consumes ConfigSchema/FontCatalog/ThemeSelection, while App consumes
# SettingsWindow. A single app library would make ui -> app -> ui a cycle.

set(POPTERM_SHELL_INTEGRATION_DIR
    ${PROJECT_SOURCE_DIR}/examples/shell-integration)
set(POPTERM_SHELL_INTEGRATION_SCRIPTS
    ${POPTERM_SHELL_INTEGRATION_DIR}/popterm-integration.bash
    ${POPTERM_SHELL_INTEGRATION_DIR}/popterm-integration.zsh
    ${POPTERM_SHELL_INTEGRATION_DIR}/popterm-integration.fish)
set(POPTERM_SHELL_INTEGRATION_HEADER
    ${CMAKE_CURRENT_BINARY_DIR}/ShellIntegrationScripts.h)
add_custom_command(
    OUTPUT ${POPTERM_SHELL_INTEGRATION_HEADER}
    COMMAND ${CMAKE_COMMAND}
        -DSCRIPT_DIR=${POPTERM_SHELL_INTEGRATION_DIR}
        -DOUTPUT=${POPTERM_SHELL_INTEGRATION_HEADER}
        -P ${PROJECT_SOURCE_DIR}/cmake/EmbedShellScripts.cmake
    DEPENDS ${POPTERM_SHELL_INTEGRATION_SCRIPTS}
            ${PROJECT_SOURCE_DIR}/cmake/EmbedShellScripts.cmake
    VERBATIM)

add_library(popterm_config STATIC
    Config.cpp
    ConfigSchema.cpp
    FontCatalog.cpp
    ShellIntegration.cpp
    SystemFonts.cpp
    ThemeSelection.cpp
    ${POPTERM_SHELL_INTEGRATION_HEADER}
)
set_source_files_properties(${POPTERM_SHELL_INTEGRATION_HEADER}
    PROPERTIES GENERATED TRUE)
target_include_directories(popterm_config PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR})
add_library(popterm::config ALIAS popterm_config)

# Config.h includes render/FontSpec.h, a header-only value type. The include
# root comes from popterm_flags, so this is a compile-time edge without a link
# dependency on the renderer. Moving FontSpec.h to core/ would make the graph
# fully explicit; it is deliberately left in place for now.
target_link_libraries(popterm_config PUBLIC popterm_core)
if(APPLE)
    target_link_libraries(popterm_config PRIVATE
        "-framework CoreFoundation"
        "-framework CoreText")
elseif(UNIX)
    target_link_libraries(popterm_config PRIVATE
        ${POPTERM_FONTCONFIG_TARGET})
endif()

add_library(popterm_app STATIC
    Activation.cpp
    App.cpp
    Clipboard.cpp
    EventWake.cpp
    InputRouter.cpp
    PresentationController.cpp
    SingleInstance.cpp
    TerminalSession.cpp
    TextInput.cpp
    UpdateCheck.cpp
    UpdateHost.cpp
    UpdateManifest.cpp
    UpdateService.cpp
    UpdateState.cpp
    WindowController.cpp
    WindowIcon.cpp
)
add_library(popterm::app ALIAS popterm_app)

target_link_libraries(popterm_app
    PUBLIC popterm_config popterm_term popterm_render popterm_platform_os
    PRIVATE popterm_ui ${POPTERM_SDL3_TARGET})
