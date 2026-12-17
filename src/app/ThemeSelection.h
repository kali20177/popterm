// Theme picker choices and settings validation, split out of SettingsWindow so
// both are testable without ImGui/SDL.
#pragma once

#include <string>
#include <vector>

#include "app/Config.h"

namespace pt {

// One entry of the theme combo. `preset` is the preset index, or -1 for the
// "Custom" entry (which keeps the current colours without a preset/file).
struct ThemeChoice {
    std::string label;
    int preset = -1;
};

// "Custom" first (using `customLabel` so the caller can translate it), then
// every preset in table order.
std::vector<ThemeChoice> themeChoices(const char* customLabel = "Custom");

// The preset backing the current config, or -1 for Custom. Custom wins when a
// theme file is active, no preset name is stored, the colours match no preset,
// or the stored name is not exactly the matched preset's canonical slug. This
// mirrors the historical combo rule; aliases are canonicalised on load or by
// canonicalizeThemeName() before they can match.
int themeSelectedPreset(const Config& cfg);

// Index into themeChoices(): 0 for Custom, preset index + 1 otherwise.
int themeSelection(const Config& cfg);

// Applies one choice. preset >= 0 applies its full 16-colour palette, stores
// its canonical slug and clears themeFile; -1 clears themeName and themeFile
// while keeping the colours currently on screen (Config::diff then writes
// those colours out). Any other value is ignored.
void selectThemeChoice(Config* cfg, int preset);

// Rewrites cfg->themeName to the canonical preset slug when it is an alias or
// a display-name spelling. Unknown and empty names are left untouched.
// Returns true when the stored spelling changed.
bool canonicalizeThemeName(Config* cfg);

// Validation for the Apply button: terminal font path, then UI font path,
// then every enabled hotkey in panel order, then the theme (name resolves to
// a preset/alias, a non-empty theme file exists and loads). Returns an empty
// string when valid, or the first problem in that order. Messages follow
// `chinese`. Theme file paths are resolved like Config::load does, relative
// to `configPath` when given.
std::string validateSettings(const Config& cfg, bool chinese,
                             const std::string& configPath = {});

// Mutable overload: canonicalises an alias theme name first, then validates,
// so applying the panel writes the canonical slug.
std::string validateSettings(Config* cfg, bool chinese,
                             const std::string& configPath = {});

}  // namespace pt
