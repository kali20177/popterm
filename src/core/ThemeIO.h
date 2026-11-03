// Theme file import: Alacritty TOML, Windows Terminal JSON schemes and iTerm2
// .itermcolors plists all reduce to the same Theme value.
#pragma once

#include <string>

#include "core/Types.h"

namespace pt {

struct ThemeScheme {
    std::string name;  // display name when the file carries one, else empty
    Theme theme;
};

// Format is detected from the extension and content: .itermcolors / XML plist,
// .json (Windows Terminal colour scheme), otherwise Alacritty TOML.
// out->theme starts from makeDefaultTheme(), so omitted entries keep the
// default 256-colour cube instead of becoming black.
bool loadThemeFile(const std::string& path, ThemeScheme* out, std::string* err);

}  // namespace pt
