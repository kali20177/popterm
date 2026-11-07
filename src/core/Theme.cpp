#include "core/Types.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <utility>

namespace pt {

namespace {
struct Preset {
    const char* name;
    const char* slug;
    uint32_t fg;
    uint32_t bg;
    uint32_t cursor;
    uint32_t selection;
    uint32_t ansi[16];
};

// Complete schemes: the four base colours and the 16 ANSI colours. The 6x6x6
// cube and greyscale ramp come from makeDefaultTheme().
const Preset kPresets[] = {
    {"Catppuccin Mocha",
     "catppuccin-mocha",
     0xCDD6F4,
     0x1E1E2E,
     0xF5E0DC,
     0x585B70,
     {0x45475A, 0xF38BA8, 0xA6E3A1, 0xF9E2AF, 0x89B4FA, 0xCBA6F7, 0x89DCEB,
      0xBAC2DE, 0x585B70, 0xF38BA8, 0xA6E3A1, 0xF9E2AF, 0x89B4FA, 0xCBA6F7,
      0x89DCEB, 0xA6ADC8}},
    {"Catppuccin Latte",
     "catppuccin-latte",
     0x4C4F69,
     0xEFF1F5,
     0xDC8A78,
     0xBCC0CC,
     {0x5C5F77, 0xD20F39, 0x40A02B, 0xDF8E1D, 0x1E66F5, 0xEA76CB, 0x179299,
      0xACB0BE, 0x6C6F85, 0xD20F39, 0x40A02B, 0xDF8E1D, 0x1E66F5, 0xEA76CB,
      0x179299, 0xBCC0CC}},
    {"Nord",
     "nord",
     0xD8DEE9,
     0x2E3440,
     0xD8DEE9,
     0x4C566A,
     {0x3B4252, 0xBF616A, 0xA3BE8C, 0xEBCB8B, 0x81A1C1, 0xB48EAD, 0x88C0D0,
      0xE5E9F0, 0x4C566A, 0xBF616A, 0xA3BE8C, 0xEBCB8B, 0x81A1C1, 0xB48EAD,
      0x8FBCBB, 0xECEFF4}},
    {"Solarized Dark",
     "solarized-dark",
     0x839496,
     0x002B36,
     0x93A1A1,
     0x073642,
     {0x073642, 0xDC322F, 0x859900, 0xB58900, 0x268BD2, 0xD33682, 0x2AA198,
      0xEEE8D5, 0x002B36, 0xCB4B16, 0x586E75, 0x657B83, 0x839496, 0x6C71C4,
      0x93A1A1, 0xFDF6E3}},
    {"Gruvbox Dark",
     "gruvbox-dark",
     0xEBDBB2,
     0x282828,
     0xEBDBB2,
     0x504945,
     {0x282828, 0xCC241D, 0x98971A, 0xD79921, 0x458588, 0xB16286, 0x689D6A,
      0xA89984, 0x928374, 0xFB4934, 0xB8BB26, 0xFABD2F, 0x83A598, 0xD3869B,
      0x8EC07C, 0xEBDBB2}},
    {"Tokyo Night",
     "tokyo-night",
     0xC0CAF5,
     0x1A1B26,
     0xC0CAF5,
     0x33467C,
     {0x15161E, 0xF7768E, 0x9ECE6A, 0xE0AF68, 0x7AA2F7, 0xBB9AF7, 0x7DCFFF,
      0xA9B1D6, 0x414868, 0xF7768E, 0x9ECE6A, 0xE0AF68, 0x7AA2F7, 0xBB9AF7,
      0x7DCFFF, 0xC0CAF5}},
};  // kPresets

// Compatibility spellings for the preset slugs. Slugs never change; renaming
// or removing a preset must add the old slug here first, with deprecated=true
// so Config::load canonicalises it and warns. Every target must be an existing
// preset slug (tests/test_theme.cpp pins that invariant).
constexpr ThemePresetAlias kThemePresetAliases[] = {
    {"catppuccin", "catppuccin-mocha", false},
    {"latte", "catppuccin-latte", false},
    {"mocha", "catppuccin-mocha", false},
    {"gruvbox", "gruvbox-dark", false},
    {"solarized", "solarized-dark", false},
    {"tokyo", "tokyo-night", false},
    {"tokyonight", "tokyo-night", false},
};

int presetIndexForSlug(std::string_view slug) {
    for (int i = 0; i < static_cast<int>(sizeof(kPresets) / sizeof(kPresets[0]));
         ++i) {
        if (slug == kPresets[i].slug) return i;
    }
    return -1;
}

Color fromPacked(uint32_t v) {
    return Color{(std::to_underlying(Color::kRgb) << 30) | (v & 0xFFFFFFu)};
}

std::string trimSpaces(const std::string& text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end &&
           std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

std::string normalized(const std::string& text) {
    const std::string trimmed = trimSpaces(text);
    std::string out;
    out.reserve(trimmed.size());
    for (char ch : trimmed) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == ' ' || c == '_') {
            out.push_back('-');
        } else {
            out.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    return out;
}
}  // namespace

namespace {
// Follows palette entries and default sentinels until a truecolor value is
// reached. `depth` counts links already taken, so at most four are followed
// before the walk gives up and returns the caller's fallback.
uint32_t resolveColor(Color color, const Theme& theme, uint32_t fallback,
                      int depth) {
    switch (color.kind()) {
        case Color::kRgb:
            return color.rgbValue();
        case Color::kPalette: {
            if (depth >= 4) return fallback;
            const Color entry = theme.palette[color.index() & 0xFFu];
            // A palette entry pointing at itself would recurse forever.
            if (entry.kind() == Color::kPalette &&
                entry.index() == color.index()) {
                return fallback;
            }
            return resolveColor(entry, theme, fallback, depth + 1);
        }
        case Color::kDefaultFg:
            if (depth >= 4) return fallback;
            return resolveColor(theme.defaultFg, theme, fallback, depth + 1);
        case Color::kDefaultBg:
            if (depth >= 4) return fallback;
            return resolveColor(theme.defaultBg, theme, fallback, depth + 1);
    }
    return fallback;
}
}  // namespace

uint32_t Theme::resolve(Color color, uint32_t fallback) const {
    return resolveColor(color, *this, fallback, 0);
}

Theme makeDefaultTheme() {
    Theme t;
    const Preset& mocha = kPresets[0];
    t.defaultFg = fromPacked(mocha.fg);
    t.defaultBg = fromPacked(mocha.bg);
    t.cursor = fromPacked(mocha.cursor);
    t.selection = fromPacked(mocha.selection);
    for (int i = 0; i < 16; ++i) t.palette[i] = fromPacked(mocha.ansi[i]);

    // 6x6x6 colour cube.
    static const uint8_t steps[6] = {0, 95, 135, 175, 215, 255};
    for (int r = 0; r < 6; ++r) {
        for (int g = 0; g < 6; ++g) {
            for (int b = 0; b < 6; ++b) {
                int idx = 16 + 36 * r + 6 * g + b;
                t.palette[idx] =
                    Color::rgb(steps[r], steps[g], steps[b]);
            }
        }
    }
    // 24-step greyscale ramp.
    for (int i = 0; i < 24; ++i) {
        uint8_t v = static_cast<uint8_t>(8 + i * 10);
        t.palette[232 + i] = Color::rgb(v, v, v);
    }
    return t;
}

int themePresetCount() {
    return static_cast<int>(sizeof(kPresets) / sizeof(kPresets[0]));
}

const char* themePresetName(int index) {
    if (index < 0 || index >= themePresetCount()) return "Custom";
    return kPresets[index].name;
}

const char* themePresetSlug(int index) {
    if (index < 0 || index >= themePresetCount()) return "";
    return kPresets[index].slug;
}

std::span<const ThemePresetAlias> themePresetAliases() {
    return kThemePresetAliases;
}

std::string canonicalThemePresetSlug(
    const std::string& slug, std::span<const ThemePresetAlias> aliases,
    bool* wasAlias, bool* deprecated) {
    if (wasAlias) *wasAlias = false;
    if (deprecated) *deprecated = false;

    const std::string wanted = normalized(slug);
    if (wanted.empty()) return {};

    // Canonical slugs and display names always win over an alias.
    for (int i = 0; i < themePresetCount(); ++i) {
        if (wanted == kPresets[i].slug ||
            wanted == normalized(kPresets[i].name)) {
            return kPresets[i].slug;
        }
    }

    for (const ThemePresetAlias& alias : aliases) {
        if (wanted != normalized(alias.alias)) continue;
        // An alias whose target is not a preset is not canonical: report it as
        // unknown instead of handing back a slug no preset owns.
        const int target = presetIndexForSlug(alias.target);
        if (target < 0) return {};
        if (wasAlias) *wasAlias = true;
        if (deprecated) *deprecated = alias.deprecated;
        return themePresetSlug(target);
    }
    return {};
}

std::string canonicalThemePresetSlug(const std::string& slug, bool* wasAlias,
                                     bool* deprecated) {
    return canonicalThemePresetSlug(slug, themePresetAliases(), wasAlias,
                                    deprecated);
}

int findThemePreset(const std::string& name) {
    const std::string canonical = canonicalThemePresetSlug(name);
    if (canonical.empty()) return -1;
    return presetIndexForSlug(canonical);
}

void applyThemePreset(int index, Theme* theme) {
    if (!theme || index < 0 || index >= themePresetCount()) return;
    const Preset& p = kPresets[index];
    theme->defaultFg = fromPacked(p.fg);
    theme->defaultBg = fromPacked(p.bg);
    theme->cursor = fromPacked(p.cursor);
    theme->selection = fromPacked(p.selection);
    for (int i = 0; i < 16; ++i) {
        theme->palette[i] = fromPacked(p.ansi[i]);
    }
}

int matchThemePreset(const Theme& theme) {
    for (int i = 0; i < themePresetCount(); ++i) {
        const Preset& p = kPresets[i];
        if (theme.defaultFg != fromPacked(p.fg) ||
            theme.defaultBg != fromPacked(p.bg) ||
            theme.cursor != fromPacked(p.cursor) ||
            theme.selection != fromPacked(p.selection)) {
            continue;
        }
        bool paletteMatches = true;
        for (int c = 0; c < 16; ++c) {
            if (theme.palette[c] != fromPacked(p.ansi[c])) {
                paletteMatches = false;
                break;
            }
        }
        if (paletteMatches) return i;
    }
    return -1;
}

}  // namespace pt
