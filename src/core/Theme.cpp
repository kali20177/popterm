#include "core/Types.h"

namespace pt {

namespace {
constexpr uint32_t rgb(uint32_t r, uint32_t g, uint32_t b) {
    return (1u << 30) | (r << 16) | (g << 8) | b;
}

struct Preset {
    const char* name;
    uint32_t fg;
    uint32_t bg;
    uint32_t cursor;
    uint32_t selection;
};

const Preset kPresets[] = {
    {"Catppuccin Mocha", 0xCDD6F4, 0x1E1E2E, 0xF5E0DC, 0x585B70},
    {"Catppuccin Latte", 0x4C4F69, 0xEFF1F5, 0xDC8A78, 0xBCC0CC},
    {"Nord", 0xD8DEE9, 0x2E3440, 0xD8DEE9, 0x4C566A},
    {"Solarized Dark", 0x839496, 0x002B36, 0x93A1A1, 0x073642},
    {"Gruvbox Dark", 0xEBDBB2, 0x282828, 0xEBDBB2, 0x504945},
    {"Tokyo Night", 0xC0CAF5, 0x1A1B26, 0xC0CAF5, 0x33467C},
};

Color fromPacked(uint32_t v) { return Color{v}; }
}  // namespace

Theme makeDefaultTheme() {
    Theme t;
    t.defaultFg = Color::rgb(0xCD, 0xD6, 0xF4);
    t.defaultBg = Color::rgb(0x1E, 0x1E, 0x2E);
    t.cursor = Color::rgb(0xF5, 0xE0, 0xDC);
    t.selection = Color::rgb(0x58, 0x5B, 0x70);

    static const uint32_t base[16] = {
        rgb(0x45, 0x47, 0x5A), rgb(0xF3, 0x8B, 0xA8), rgb(0xA6, 0xE3, 0xA1),
        rgb(0xF9, 0xE2, 0xAF), rgb(0x89, 0xB4, 0xFA), rgb(0xCB, 0xA6, 0xF7),
        rgb(0x89, 0xDC, 0xEB), rgb(0xBA, 0xC2, 0xDE), rgb(0x58, 0x5B, 0x70),
        rgb(0xF3, 0x8B, 0xA8), rgb(0xA6, 0xE3, 0xA1), rgb(0xF9, 0xE2, 0xAF),
        rgb(0x89, 0xB4, 0xFA), rgb(0xCB, 0xA6, 0xF7), rgb(0x89, 0xDC, 0xEB),
        rgb(0xA6, 0xAD, 0xC8),
    };
    for (int i = 0; i < 16; ++i) t.palette[i] = Color{base[i]};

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

void applyThemePreset(int index, Theme* theme) {
    if (!theme || index < 0 || index >= themePresetCount()) return;
    const Preset& p = kPresets[index];
    theme->defaultFg = fromPacked(p.fg);
    theme->defaultBg = fromPacked(p.bg);
    theme->cursor = fromPacked(p.cursor);
    theme->selection = fromPacked(p.selection);
}

int matchThemePreset(const Theme& theme) {
    for (int i = 0; i < themePresetCount(); ++i) {
        const Preset& p = kPresets[i];
        if (theme.defaultFg == fromPacked(p.fg) &&
            theme.defaultBg == fromPacked(p.bg) &&
            theme.cursor == fromPacked(p.cursor) &&
            theme.selection == fromPacked(p.selection)) {
            return i;
        }
    }
    return -1;
}

}  // namespace pt
