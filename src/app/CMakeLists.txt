# The application directory produces two libraries.
#
#   popterm_config  - Config, ConfigSchema, FontCatalog, SystemFonts and
#                     ThemeSelection.
#                     No SDL and no ImGui: settings logic and its tests live
#                     here.
#   popterm_app     - App, input routing, presentation and window controllers,
#                     TerminalSession and single-instance IPC.
#
# The split is what keeps the dependency graph acyclic: SettingsWindow (ui)
# consumes ConfigSchema/FontCatalog/ThemeSelection, while App consumes
# SettingsWindow. A single app library would make ui -> app -> ui a cycle.

add_library(popterm_config STATIC
    Config.cpp
    ConfigSchema.cpp
    FontCatalog.cpp
    SystemFonts.cpp
    ThemeSelection.cpp
)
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
