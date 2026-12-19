# popterm_ui: the Dear ImGui settings panel.
#
# SDL is PUBLIC because SettingsWindow.h includes SDL_events.h. ImGui is an
# implementation detail of the panel sources and only linked PRIVATE, so
# consumers of this target do not inherit ImGui headers.

add_library(popterm_ui STATIC FontMappings.cpp SettingsCapabilities.cpp
                                 SettingsGlyphs.cpp SettingsWindow.cpp
                                 SettingsUi.cpp)
add_library(popterm::ui ALIAS popterm_ui)

target_link_libraries(popterm_ui
    PUBLIC popterm_config ${POPTERM_SDL3_TARGET}
    PRIVATE popterm_imgui)
