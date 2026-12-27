// The exact glyph set the settings panel displays.
//
// The panel is bilingual (Chinese and English) and every label, tooltip, enum
// choice and status line that can appear in it comes from either the config
// schema or the static UI text collected here. ImGui 1.93 loads glyphs on
// demand from the merged UI faces, so this set is the preload/coverage set for
// backends without dynamic textures and the documented source of the glyph
// range. Arbitrary text typed into fields or shown in paths is still resolved
// from the merged CJK face on demand.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "app/ConfigSchema.h"

namespace pt {

// Every static string the settings panel can draw, in both languages.
// SettingsWindow and helper modules use these accessors so the collection
// below stays the single list of panel copy.
enum class SettingsUiText {
    Settings,
    SearchPlaceholder,
    ConfigFile,
    Done,
    SearchResults,
    NoMatchingSettings,
    SearchHint,
    CloseWithEsc,
    SettingsWindowTitle,
    SystemUiFont,
    SystemFont,
    FontFilter,
    CustomSuffix,
    NoMatchingFonts,
    ClearBinding,
    PressKeys,
    NotSet,
    CustomTheme,
    FontFileNotFound,
    UiFontFileNotFound,
    ShortcutPrefix,
    UnknownTheme,
    ThemeFileNotFound,
    ThemeFilePrefix,
    SaveFailed,
    UpdateSection,
    UpdateCurrentVersion,
    UpdateLastChecked,
    UpdateNeverChecked,
    UpdateCheckNow,
    UpdateChecking,
    UpdateIdle,
    UpdateUpToDate,
    UpdateAvailablePrefix,
    UpdateCheckFailedPrefix,
    UpdateOpenPage,
    UpdateNotes,
    UpdateDownloadInstall,
    UpdateDownloading,
    UpdateVerifying,
    UpdateInstalling,
    InstallFailedPrefix,
    UpdateManualCommand,
    ShellIntegrationSection,
    ShellIntegrationShell,
    ShellIntegrationStartupFile,
    ShellIntegrationInstalled,
    ShellIntegrationNotInstalled,
    ShellIntegrationInstall,
    ShellIntegrationReinstall,
    ShellIntegrationUnsupported,
    ShellIntegrationHint,
    ShellIntegrationMissingHome,
    ShellIntegrationRelativeZdotdir,
    ShellIntegrationMissingConfigDir,
    Count,
};

const char* settingsUiText(SettingsUiText id, bool chinese);

const char* settingsGroupLabel(SettingsGroup group, bool chinese);
const char* settingsTabTitle(SettingsTab tab, bool chinese);

// Concatenated text for every string that can be drawn by the panel: static
// copy, config schema labels/tooltips/enum choices, capability notes, theme
// preset names and validation messages.
const std::string& settingsUiGlyphText();

// Sorted unique BMP codepoints covered by settingsUiGlyphText() plus printable
// ASCII (for user input in the UI faces). Control characters are excluded.
const std::vector<std::uint32_t>& settingsUiGlyphCodepoints();

bool settingsUiGlyphInRange(std::uint32_t codepoint);

// Diagnostics for the current settings ImGui context (used by the panel's
// glyph-coverage tests and logs). uiFontRendersGlyph() asks the loaded body
// face for a real glyph, loading it from the merged fallback face on demand
// when the curated range does not contain it yet.
bool uiFontRendersGlyph(std::uint32_t codepoint);
std::size_t uiLoadedGlyphCount();
std::size_t uiAtlasTextureWidth();
std::size_t uiAtlasTextureHeight();

}  // namespace pt
