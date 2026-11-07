// Theme file import: Alacritty TOML, Windows Terminal JSON schemes and iTerm2
// .itermcolors plists all reduce to the same Theme value.
#pragma once

#include <string>

#include "core/Result.h"
#include "core/Types.h"

namespace pt {

struct ThemeScheme {
    std::string name;  // display name when the file carries one, else empty
    Theme theme;
};

// Format is detected from the file's basename extension and content:
// .itermcolors / XML plist, .json (Windows Terminal colour scheme), otherwise
// Alacritty TOML. The returned theme starts from makeDefaultTheme(), so omitted
// entries keep the default 256-colour cube instead of becoming black.
//
// A theme with no recognised colours is an error: this keeps --import-theme
// from replacing a working theme with an empty one. The error message is
// user-visible (--import-theme, settings validation).
Result<ThemeScheme> loadThemeFile(const std::string& path);

// Windows Terminal settings.json can carry several schemes under
// "schemes": [ ... ]. schemeName selects one by its "name" value; an empty
// selector accepts a single-scheme file and fails with the list of names when
// the file contains several. Other formats ignore the selector.
Result<ThemeScheme> loadThemeFile(const std::string& path,
                                  const std::string& schemeName);

}  // namespace pt
