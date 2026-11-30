// Core value types shared by the terminal core, renderer and UI shell.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace pt {

// ---------------------------------------------------------------------------
// Color
// ---------------------------------------------------------------------------
// Packed 32-bit colour that can represent palette entries, truecolor, and the
// two "default" colours without any side table:
//
//   bits 31..30  kind
//   bits 23..0   payload (palette index or 0xRRGGBB)
//
// Palette colours survive theme switches: only the palette is swapped.
struct Color {
    enum Kind : uint32_t {
        kPalette   = 0,
        kRgb       = 1,
        kDefaultFg = 2,
        kDefaultBg = 3,
    };

    uint32_t v = (kDefaultFg << 30);

    static constexpr Color palette(uint32_t index) {
        return Color{std::to_underlying(kPalette) << 30 | (index & 0xFFu)};
    }
    static constexpr Color rgb(uint8_t r, uint8_t g, uint8_t b) {
        return Color{std::to_underlying(kRgb) << 30 | (uint32_t(r) << 16) |
                     (uint32_t(g) << 8) | uint32_t(b)};
    }
    static constexpr Color defaultFg() {
        return Color{std::to_underlying(kDefaultFg) << 30};
    }
    static constexpr Color defaultBg() {
        return Color{std::to_underlying(kDefaultBg) << 30};
    }

    constexpr uint32_t kind() const { return v >> 30; }
    constexpr uint32_t index() const { return v & 0xFFu; }
    constexpr uint32_t rgbValue() const { return v & 0xFFFFFFu; }
    constexpr bool isDefaultFg() const { return kind() == kDefaultFg; }
    constexpr bool isDefaultBg() const { return kind() == kDefaultBg; }

    friend constexpr bool operator==(Color a, Color b) = default;
};

// ---------------------------------------------------------------------------
// Cell
// ---------------------------------------------------------------------------
enum CellFlags : uint32_t {
    kCellWidthMask   = 0x3u,      // 0, 1, 2 (2 = wide)
    kCellWideRight   = 1u << 2,   // right half of a wide cell (never drawn)
    kCellExt         = 1u << 3,   // cp is an index into the extension arena
    kCellBold        = 1u << 4,
    kCellDim         = 1u << 5,
    kCellItalic      = 1u << 6,
    kCellUnderline   = 1u << 7,
    kCellBlink       = 1u << 10,
    kCellReverse     = 1u << 11,
    kCellStrike      = 1u << 12,
    kCellProtected   = 1u << 13,
    kCellWrapped     = 1u << 14,
};

// 16 bytes is a hard design constraint: keep it cache friendly and make cell
// copies a single 16-byte move.
struct Cell {
    uint32_t cp = ' ';
    Color    fg = Color::defaultFg();
    Color    bg = Color::defaultBg();
    uint32_t flags = 1;  // width = 1

    uint32_t width() const { return flags & kCellWidthMask; }
    bool isWideRight() const { return (flags & kCellWideRight) != 0; }
};
static_assert(sizeof(Cell) == 16, "Cell must stay 16 bytes");

struct CellView {
    Cell cell{};
    bool valid = false;
};

// ---------------------------------------------------------------------------
// Cursor
// ---------------------------------------------------------------------------
struct CursorState {
    int  x = 0;
    int  y = 0;
    bool visible = true;
    bool blink = true;
    int  shape = 1;  // 1 = block, 2 = underline, 3 = bar
};

// Columns a codepoint occupies on the grid (wcwidth subset used for IME
// preedit layout and label text; libvterm owns the authoritative width for
// screen cells).
inline int codepointCellWidth(uint32_t cp) {
    if (cp == 0) return 0;
    if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0)) return 0;  // C0/C1 controls
    // Combining marks, format controls and variation selectors. This is the
    // zero-width set libvterm merges into one cell (base + extras), so the
    // renderer classifies cluster parts exactly like the parser did.
    if ((cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
        (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
        (cp >= 0xFE20 && cp <= 0xFE2F) ||
        // ZWSP..RLM (zero-width joiner is U+200D), bidi controls and
        // invisible operators, BOM/ZWNBSP.
        (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) ||
        (cp >= 0x2060 && cp <= 0x2063) || (cp >= 0x206A && cp <= 0x206F) ||
        cp == 0xFEFF ||
        // Variation selectors VS1..VS16 and VS17..VS256.
        (cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0xE0100 && cp <= 0xE01EF)) {
        return 0;
    }
    if (cp >= 0x1100 &&
        (cp <= 0x115F || cp == 0x2329 || cp == 0x232A ||
         (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) ||
         (cp >= 0xAC00 && cp <= 0xD7A3) ||
         (cp >= 0xF900 && cp <= 0xFAFF) ||
         (cp >= 0xFE10 && cp <= 0xFE19) ||
         (cp >= 0xFE30 && cp <= 0xFE6F) ||
         (cp >= 0xFF00 && cp <= 0xFF60) ||
         (cp >= 0xFFE0 && cp <= 0xFFE6) ||
         (cp >= 0x1F1E6 && cp <= 0x1F1FF) ||
         (cp >= 0x1F300 && cp <= 0x1FAFF) ||
         (cp >= 0x20000 && cp <= 0x3FFFD))) {
        return 2;
    }
    return 1;
}

// Uncommitted IME composition, drawn at the cursor until SDL commits it.
struct PreeditOverlay {
    std::string text;
    int x = 0;  // display cell of the cursor
    int y = 0;
};

// Inline context menu (SDL3 has no native menus). Rows are fixed and painted
// top to bottom in this order. The app fills in the localized labels and the
// per-row enabled flags every frame; a disabled row is painted grey and does
// not accept a click.
constexpr int kMenuPadding = 4;

enum class MenuItem : uint8_t {
    Copy = 0,
    Paste,
    NewTab,
    SplitRight,
    SplitDown,
    ClosePane,
    ClearScreen,
    // Zooms the focused pane to the tab's content area, or restores the split
    // layout. The label follows the active tab's state.
    TogglePaneZoom,
    Settings,
};

inline constexpr int kMenuItemCount = 9;
static_assert(static_cast<int>(MenuItem::Settings) == kMenuItemCount - 1);

// Rows are indexed by their MenuItem value, so the app can hand the router one
// enablement mask without also handing over the label list. The mask needs one
// bit per row, which is why it is 16 bits wide.
inline bool menuItemEnabled(uint16_t enabledMask, int item) {
    return item >= 0 && item < kMenuItemCount &&
           ((enabledMask >> item) & 1u) != 0;
}

struct MenuOverlay {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    int itemHeight = 0;
    int hovered = -1;  // -1 = none, otherwise a MenuItem index
    // App fills both arrays every frame from app/MenuSpec.h's kMenuEntries;
    // core only carries the shape, so it does not include the app layer.
    std::array<std::string, kMenuItemCount> labels{};
    std::array<bool, kMenuItemCount> enabled{
        true, true, true, true, true, true, true, true, true};
};

// ---------------------------------------------------------------------------
// Geometry (top-left origin, SDL coordinates)
// ---------------------------------------------------------------------------
struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool operator==(const Rect&) const = default;
    bool contains(int px, int py) const {
        return px >= x && py >= y && px < x + w && py < y + h;
    }
};

struct Point {
    int x = 0;
    int y = 0;
};

// In-grid search bar. `rect` is in window points; `current` is the 0-based
// index of the selected match (-1 when there is none) and `total` the number
// of matches. `hint` is the localized placeholder drawn while `query` is
// empty. The panel is drawn above the grid and below the context menu; it
// never overlaps the tab strip.
struct SearchOverlay {
    Rect rect;
    std::string query;
    std::string hint = "Search";
    int current = -1;
    int total = 0;
    bool focused = true;
};

// One row of a search match translated to display coordinates (y == 0 is the
// top of the current viewport). A match that crosses a soft wrap contributes
// one SearchHighlight per covered row. Columns are inclusive; a wide CJK match
// covers both of its cell halves. `current` marks the selected match, painted
// stronger.
struct SearchHighlight {
    int row = 0;
    int startCol = 0;
    int endCol = 0;
    bool current = false;
};

// Hovered link decoration in display coordinates. Columns are inclusive; a wide
// cell covers both of its halves. App sets it only while the pointer is over a
// detected link (OSC 8 or visible-text URL), so the painter never re-runs link
// detection.
struct LinkHighlight {
    int row = 0;
    int startCol = 0;
    int endCol = 0;
};

// Inclusive cell range in display coordinates (y == 0 is the top of the
// current viewport, so scrolling moves a selection with the text).
struct SelRange {
    int startX = 0;
    int startY = 0;
    int endX = 0;
    int endY = 0;

    bool empty() const {
        return startY > endY || (startY == endY && startX > endX);
    }
};

inline SelRange normalizeSelection(int ax, int ay, int bx, int by) {
    if (ay > by || (ay == by && ax > bx)) {
        return SelRange{bx, by, ax, ay};
    }
    return SelRange{ax, ay, bx, by};
}

// ---------------------------------------------------------------------------
// Theme
// ---------------------------------------------------------------------------
// Number of ANSI palette entries a theme file/config owns. The Theme struct
// stores 256 resolution slots (the xterm cube and greys live there), but the
// user-editable, saved and compared palette is always the 16 ANSI colours.
inline constexpr int kThemePaletteSize = 16;

struct Theme {
    Color defaultFg = Color::rgb(0xCD, 0xD6, 0xF4);
    Color defaultBg = Color::rgb(0x1E, 0x1E, 0x2E);
    Color cursor    = Color::rgb(0xF5, 0xE0, 0xDC);
    Color selection = Color::rgb(0x58, 0x5B, 0x70);
    Color palette[256] = {};

    // The single colour resolver: palette entries and the default sentinels
    // are followed recursively (at most 4 hops) until a truecolor value is
    // reached. A palette self-cycle or depth exhaustion yields `fallback`.
    uint32_t resolve(Color color, uint32_t fallback = 0xFFFFFF) const;
};

// xterm-256colour default palette (16 system colours + 6x6x6 cube + greys).
Theme makeDefaultTheme();

// Named theme presets: four base colours plus the 16 ANSI colours.
int themePresetCount();
const char* themePresetName(int index);
const char* themePresetSlug(int index);

// One compatibility spelling for a preset slug. Preset slugs are immutable:
// renaming or removing a preset ships an alias pointing at the new/current
// slug first. `deprecated` marks an alias kept only for old config files; the
// loader canonicalises it and warns, so the next save writes the current slug.
struct ThemePresetAlias {
    const char* alias = "";   // accepted spelling, normalised for lookup
    const char* target = "";  // canonical preset slug (must exist)
    bool deprecated = false;
};

// The built-in alias table, exposed so callers and tests can verify the
// invariant that every target resolves to an existing preset.
std::span<const ThemePresetAlias> themePresetAliases();

// Accepts a slug ("tokyo-night"), a display name ("Tokyo Night") or an alias
// ("tokyonight"), case-insensitively with spaces/underscores folded to '-'.
// Returns the canonical preset slug, or an empty string when unknown.
// `wasAlias` reports an alias match (a display name is not an alias), and
// `deprecated` reports whether that alias is marked deprecated.
std::string canonicalThemePresetSlug(const std::string& slug,
                                     bool* wasAlias = nullptr,
                                     bool* deprecated = nullptr);

// Same resolver against an explicit table; the default overload above uses
// themePresetAliases(). Tests use this to exercise the deprecation flag and
// the "target must exist" invariant without adding fake aliases to the
// production table.
std::string canonicalThemePresetSlug(
    const std::string& slug, std::span<const ThemePresetAlias> aliases,
    bool* wasAlias = nullptr, bool* deprecated = nullptr);

// Accepts a slug ("tokyo-night"), a display name ("Tokyo Night") or an alias,
// case-insensitively. Returns -1 when unknown.
int findThemePreset(const std::string& name);
void applyThemePreset(int index, Theme* theme);
// Index of the preset matching the base colours and the 16-colour palette, or
// -1 for custom.
int matchThemePreset(const Theme& theme);

// ---------------------------------------------------------------------------
// Mode bits captured from the emulator (used by the renderer / input encoder)
// ---------------------------------------------------------------------------

// [term] osc52 policy. Off rejects writes and answers queries with an empty
// string; Write accepts writes but still answers queries empty; ReadWrite also
// returns the current clipboard text.
enum class Osc52Mode {
    Off,
    Write,
    ReadWrite,
};

struct TermModes {
    bool bracketedPaste = false;
    bool focusEvents = false;
    bool applicationCursor = false;
    bool applicationKeypad = false;
    bool altScreen = false;
    bool cursorVisible = true;
    bool cursorBlink = true;
    int  cursorShape = 1;  // 1 = block, 2 = underline, 3 = bar
    int  mouseMode = 0;  // 0 = off, 1 = X10, 2 = button, 3 = any
    int  modifyOtherKeys = 0;
    uint32_t kittyFlags = 0;
};

}  // namespace pt
