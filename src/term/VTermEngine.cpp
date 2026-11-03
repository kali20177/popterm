#include "term/VTermEngine.h"

#include <SDL3/SDL.h>
#include <vterm.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pt {
namespace {

// One line pushed out of the primary screen. Trailing blanks are not stored,
// so a mostly-empty line costs only the vector header.
struct HistoryLine {
    std::vector<Cell> cells;
    bool continuation = false;
};

struct Core {
    VTerm* vt = nullptr;
    VTermScreen* screen = nullptr;
    VTermState* state = nullptr;
    int cols = 0;
    int rows = 0;
    VTermEngine::OutputFn output;
    std::vector<uint8_t> rowDirty;
    uint64_t generation = 0;
    TermModes modes;
    // cursorVisible mirrors modes.cursorVisible; TermModes has no blink field
    // but the renderer needs one.
    bool cursorVisible = true;
    bool cursorBlink = true;

    // Scrollback. Charged per stored cell plus a small per-line overhead.
    std::deque<HistoryLine> history;
    size_t historyBytes = 0;
    size_t historyLimit = 8u * 1024u * 1024u;
    int scrollOffset = 0;

    std::string title;
    int bells = 0;

    // Defaults from config; DECSCUSR overrides them at runtime.
    int defaultShape = 1;
    bool defaultBlink = true;
};

constexpr size_t kHistoryLineOverhead = sizeof(HistoryLine) + 16;

Cell blankCell() { return Cell{}; }

size_t historyLineBytes(const HistoryLine& line) {
    return kHistoryLineOverhead + line.cells.size() * sizeof(Cell);
}

// A cell that a clear-to-end-of-line would leave behind. Only these are
// trimmed from the end of a history line.
bool isBlank(const Cell& c) {
    return c.cp == ' ' && c.fg.isDefaultFg() && c.bg.isDefaultBg() &&
           (c.flags & ~static_cast<uint32_t>(kCellWidthMask)) == 0 &&
           c.width() == 1;
}

Color fromVTermColor(const VTermColor& c) {
    if (VTERM_COLOR_IS_DEFAULT_FG(&c)) return Color::defaultFg();
    if (VTERM_COLOR_IS_DEFAULT_BG(&c)) return Color::defaultBg();
    if (VTERM_COLOR_IS_INDEXED(&c)) return Color::palette(c.indexed.idx);
    return Color::rgb(c.rgb.red, c.rgb.green, c.rgb.blue);
}

VTermColor toVTermColor(const Color& c) {
    VTermColor out{};
    switch (c.kind()) {
        case Color::kPalette:
            out.type = VTERM_COLOR_INDEXED;
            out.indexed.idx = static_cast<uint8_t>(c.index());
            break;
        case Color::kRgb:
            out.type = VTERM_COLOR_RGB;
            out.rgb.red = static_cast<uint8_t>((c.rgbValue() >> 16) & 0xFFu);
            out.rgb.green = static_cast<uint8_t>((c.rgbValue() >> 8) & 0xFFu);
            out.rgb.blue = static_cast<uint8_t>(c.rgbValue() & 0xFFu);
            break;
        case Color::kDefaultFg:
            out.type = VTERM_COLOR_DEFAULT_FG;
            break;
        case Color::kDefaultBg:
            out.type = VTERM_COLOR_DEFAULT_BG;
            break;
    }
    return out;
}

Cell cellFromVTerm(const VTermScreenCell& vc) {
    Cell out;
    // libvterm marks the right half of a wide glyph with UINT32_MAX and a
    // width of 1, so width <= 0 alone is not enough to detect it.
    const bool wideRight =
        vc.chars[0] == static_cast<uint32_t>(-1) || vc.width <= 0;
    out.cp = (vc.chars[0] == 0 || vc.chars[0] == static_cast<uint32_t>(-1))
                 ? ' '
                 : vc.chars[0];

    uint32_t flags = 0;
    if (wideRight) {
        flags |= kCellWideRight;
    } else if (vc.width >= 2) {
        flags |= 2u;
    } else {
        flags |= 1u;
    }
    if (vc.attrs.bold) flags |= kCellBold;
    if (vc.attrs.italic) flags |= kCellItalic;
    if (vc.attrs.underline != VTERM_UNDERLINE_OFF) flags |= kCellUnderline;
    if (vc.attrs.blink) flags |= kCellBlink;
    if (vc.attrs.reverse) flags |= kCellReverse;
    if (vc.attrs.strike) flags |= kCellStrike;
    if (vc.attrs.conceal) flags |= kCellDim;

    out.flags = flags;
    out.fg = fromVTermColor(vc.fg);
    out.bg = fromVTermColor(vc.bg);
    return out;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFFu) return;
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void trimTrailingSpaces(std::string& s) {
    while (!s.empty() && s.back() == ' ') s.pop_back();
}

void clampScroll(Core& c) {
    const int max = c.modes.altScreen ? 0 : static_cast<int>(c.history.size());
    c.scrollOffset = std::clamp(c.scrollOffset, 0, max);
}

void markRows(Core& c, int startRow, int endRow) {
    const int first = std::max(0, startRow);
    const int last = std::min(c.rows, endRow);
    for (int y = first; y < last; ++y) {
        c.rowDirty[static_cast<size_t>(y)] = 1;
    }
}

void appendHistory(Core& c, HistoryLine&& line) {
    if (c.historyLimit == 0) return;
    const size_t bytes = historyLineBytes(line);
    if (bytes > c.historyLimit) return;

    while (!c.history.empty() && c.historyBytes + bytes > c.historyLimit) {
        c.historyBytes -= historyLineBytes(c.history.front());
        c.history.pop_front();
    }
    c.history.push_back(std::move(line));
    c.historyBytes += bytes;

    // Keep the viewport anchored to the same text: one new history line means
    // one more line above the live screen.
    if (c.scrollOffset > 0) ++c.scrollOffset;
    clampScroll(c);
}

void onOutput(const char* s, size_t len, void* user) {
    auto& c = *static_cast<Core*>(user);
    if (len == 0 || !c.output) return;
    c.output(std::string_view(s, len));
}

int onDamage(VTermRect rect, void* user) {
    auto& c = *static_cast<Core*>(user);
    markRows(c, rect.start_row, rect.end_row);
    ++c.generation;
    return 1;
}

int onMoveRect(VTermRect dest, VTermRect src, void* user) {
    auto& c = *static_cast<Core*>(user);
    markRows(c, dest.start_row, dest.end_row);
    markRows(c, src.start_row, src.end_row);
    return 1;
}

int onMoveCursor(VTermPos pos, VTermPos oldpos, int visible, void* user) {
    (void)visible;
    auto& c = *static_cast<Core*>(user);
    markRows(c, oldpos.row, oldpos.row + 1);
    markRows(c, pos.row, pos.row + 1);
    return 1;
}

int onSetTermProp(VTermProp prop, VTermValue* val, void* user) {
    auto& c = *static_cast<Core*>(user);
    if (!val) return 1;
    switch (prop) {
        case VTERM_PROP_CURSORVISIBLE:
            c.cursorVisible = val->boolean != 0;
            c.modes.cursorVisible = c.cursorVisible;
            ++c.generation;
            break;
        case VTERM_PROP_CURSORBLINK:
            c.cursorBlink = val->boolean != 0;
            c.modes.cursorBlink = c.cursorBlink;
            ++c.generation;
            break;
        case VTERM_PROP_CURSORSHAPE:
            c.modes.cursorShape = val->number;
            ++c.generation;
            break;
        case VTERM_PROP_ALTSCREEN:
            c.modes.altScreen = val->boolean != 0;
            // No scrollback view of the alternate screen.
            c.scrollOffset = 0;
            // libvterm does not emit per-row damage when the alt buffer is
            // entered, so force a full repaint.
            for (uint8_t& dirty : c.rowDirty) dirty = 1;
            ++c.generation;
            break;
        case VTERM_PROP_TITLE: {
            // Title strings arrive as initial/chunk/final fragments.
            if (val->string.initial) c.title.clear();
            if (val->string.str && val->string.len > 0) {
                c.title.append(val->string.str, val->string.len);
            }
            if (val->string.final) ++c.generation;
            break;
        }
        case VTERM_PROP_MOUSE:
            c.modes.mouseMode = val->number;
            break;
        case VTERM_PROP_FOCUSREPORT:
            c.modes.focusEvents = val->boolean != 0;
            break;
        default:
            // Icon name and dynamic colours are not consumed yet.
            break;
    }
    return 1;
}

int onBell(void* user) {
    auto& c = *static_cast<Core*>(user);
    ++c.bells;
    return 1;
}

int onResize(int /*rows*/, int /*cols*/, void* /*user*/) { return 1; }

int onSbPushLine4(int cols, const VTermScreenCell* cells, bool continuation,
                  void* user) {
    auto& c = *static_cast<Core*>(user);
    HistoryLine line;
    line.continuation = continuation;
    line.cells.resize(static_cast<size_t>(cols));

    int last = -1;
    for (int x = 0; x < cols; ++x) {
        line.cells[static_cast<size_t>(x)] = cellFromVTerm(cells[x]);
        if (!isBlank(line.cells[static_cast<size_t>(x)])) last = x;
    }
    line.cells.resize(static_cast<size_t>(last + 1));
    appendHistory(c, std::move(line));
    return 1;
}

int onSbPopLine(int cols, VTermScreenCell* cells, void* user) {
    auto& c = *static_cast<Core*>(user);
    if (c.history.empty()) return 0;

    HistoryLine line = std::move(c.history.back());
    c.history.pop_back();
    c.historyBytes -= historyLineBytes(line);

    for (int x = 0; x < cols; ++x) {
        VTermScreenCell& out = cells[x];
        out = VTermScreenCell{};
        const Cell src =
            static_cast<size_t>(x) < line.cells.size()
                ? line.cells[static_cast<size_t>(x)]
                : Cell{};

        if (src.flags & kCellWideRight) {
            out.chars[0] = static_cast<uint32_t>(-1);
            out.width = 1;
        } else {
            out.chars[0] = src.cp;
            out.width = static_cast<char>(src.width() >= 2 ? 2 : 1);
        }
        out.attrs.bold = (src.flags & kCellBold) ? 1 : 0;
        out.attrs.italic = (src.flags & kCellItalic) ? 1 : 0;
        out.attrs.underline = (src.flags & kCellUnderline)
                                  ? VTERM_UNDERLINE_SINGLE
                                  : VTERM_UNDERLINE_OFF;
        out.attrs.blink = (src.flags & kCellBlink) ? 1 : 0;
        out.attrs.reverse = (src.flags & kCellReverse) ? 1 : 0;
        out.attrs.strike = (src.flags & kCellStrike) ? 1 : 0;
        out.attrs.conceal = (src.flags & kCellDim) ? 1 : 0;
        out.fg = toVTermColor(src.fg);
        out.bg = toVTermColor(src.bg);
    }

    if (c.scrollOffset > 0) --c.scrollOffset;
    clampScroll(c);
    return 1;
}

int onSbClear(void* user) {
    auto& c = *static_cast<Core*>(user);
    c.history.clear();
    c.historyBytes = 0;
    c.scrollOffset = 0;
    return 1;
}

const VTermScreenCallbacks kScreenCallbacks = {
    .damage = &onDamage,
    .moverect = &onMoveRect,
    .movecursor = &onMoveCursor,
    .settermprop = &onSetTermProp,
    .bell = &onBell,
    .resize = &onResize,
    .sb_pushline = nullptr,
    .sb_popline = &onSbPopLine,
    .sb_clear = &onSbClear,
    .sb_pushline4 = &onSbPushLine4,
};

VTermModifier toVTermMods(uint16_t sdlMod) {
    int mods = VTERM_MOD_NONE;
    if (sdlMod & SDL_KMOD_SHIFT) mods |= VTERM_MOD_SHIFT;
    if (sdlMod & SDL_KMOD_ALT) mods |= VTERM_MOD_ALT;
    if (sdlMod & SDL_KMOD_CTRL) mods |= VTERM_MOD_CTRL;
    return static_cast<VTermModifier>(mods);
}

VTermKey mapSpecialKey(uint32_t keycode) {
    switch (keycode) {
        case SDLK_RETURN:
        case SDLK_RETURN2:
            return VTERM_KEY_ENTER;
        case SDLK_KP_ENTER:
            return VTERM_KEY_KP_ENTER;
        case SDLK_TAB:
        case SDLK_KP_TAB:
            return VTERM_KEY_TAB;
        case SDLK_BACKSPACE:
        case SDLK_KP_BACKSPACE:
            return VTERM_KEY_BACKSPACE;
        case SDLK_ESCAPE:
            return VTERM_KEY_ESCAPE;
        case SDLK_UP:
            return VTERM_KEY_UP;
        case SDLK_DOWN:
            return VTERM_KEY_DOWN;
        case SDLK_LEFT:
            return VTERM_KEY_LEFT;
        case SDLK_RIGHT:
            return VTERM_KEY_RIGHT;
        case SDLK_INSERT:
            return VTERM_KEY_INS;
        case SDLK_DELETE:
            return VTERM_KEY_DEL;
        case SDLK_HOME:
            return VTERM_KEY_HOME;
        case SDLK_END:
            return VTERM_KEY_END;
        case SDLK_PAGEUP:
            return VTERM_KEY_PAGEUP;
        case SDLK_PAGEDOWN:
            return VTERM_KEY_PAGEDOWN;
        // SDL numbers the keypad 1..9,0; libvterm numbers 0..9.
        case SDLK_KP_0:
            return VTERM_KEY_KP_0;
        case SDLK_KP_1:
            return VTERM_KEY_KP_1;
        case SDLK_KP_2:
            return VTERM_KEY_KP_2;
        case SDLK_KP_3:
            return VTERM_KEY_KP_3;
        case SDLK_KP_4:
            return VTERM_KEY_KP_4;
        case SDLK_KP_5:
            return VTERM_KEY_KP_5;
        case SDLK_KP_6:
            return VTERM_KEY_KP_6;
        case SDLK_KP_7:
            return VTERM_KEY_KP_7;
        case SDLK_KP_8:
            return VTERM_KEY_KP_8;
        case SDLK_KP_9:
            return VTERM_KEY_KP_9;
        case SDLK_KP_MULTIPLY:
            return VTERM_KEY_KP_MULT;
        case SDLK_KP_PLUS:
            return VTERM_KEY_KP_PLUS;
        case SDLK_KP_COMMA:
            return VTERM_KEY_KP_COMMA;
        case SDLK_KP_MINUS:
            return VTERM_KEY_KP_MINUS;
        case SDLK_KP_PERIOD:
            return VTERM_KEY_KP_PERIOD;
        case SDLK_KP_DIVIDE:
            return VTERM_KEY_KP_DIVIDE;
        case SDLK_KP_EQUALS:
            return VTERM_KEY_KP_EQUAL;
        default:
            break;
    }
    if (keycode >= SDLK_F1 && keycode <= SDLK_F12) {
        return static_cast<VTermKey>(VTERM_KEY_FUNCTION_0 +
                                     (keycode - SDLK_F1) + 1);
    }
    return VTERM_KEY_NONE;
}

// Resolves a displayed row to either a scrollback line or a live grid row.
// `gridY` is -1 for history rows.
struct RowRef {
    const HistoryLine* history = nullptr;
    int gridY = -1;
};

bool resolveRow(const Core& c, int y, RowRef* out) {
    if (y < 0 || y >= c.rows) return false;
    if (!c.modes.altScreen && c.scrollOffset > 0) {
        const int lines = static_cast<int>(c.history.size());
        const int virtualRow = lines - c.scrollOffset + y;
        if (virtualRow < 0) return false;
        if (virtualRow < lines) {
            out->history = &c.history[static_cast<size_t>(virtualRow)];
            return true;
        }
        out->gridY = virtualRow - lines;
    } else {
        out->gridY = y;
    }
    return out->gridY >= 0 && out->gridY < c.rows;
}

}  // namespace

struct VTermEngine::Impl final : Core {};

VTermEngine::VTermEngine() : impl_(std::make_unique<Impl>()) {}

VTermEngine::~VTermEngine() { shutdown(); }

bool VTermEngine::init(int cols, int rows, OutputFn output,
                       std::string* err) {
    shutdown();
    if (cols <= 0 || rows <= 0) {
        if (err) *err = "invalid terminal size";
        return false;
    }

    Core& c = *impl_;
    c.cols = cols;
    c.rows = rows;
    c.rowDirty.assign(static_cast<size_t>(rows), 1);
    c.generation = 0;
    c.modes = TermModes{};
    c.cursorVisible = true;
    c.cursorBlink = c.defaultBlink;
    c.modes.cursorVisible = true;
    c.modes.cursorBlink = c.defaultBlink;
    c.modes.cursorShape = c.defaultShape;
    c.output = std::move(output);

    c.vt = vterm_new(rows, cols);
    if (!c.vt) {
        shutdown();
        if (err) *err = "vterm_new failed";
        return false;
    }
    vterm_set_utf8(c.vt, 1);
    vterm_output_set_callback(c.vt, &onOutput, &c);

    c.state = vterm_obtain_state(c.vt);
    c.screen = vterm_obtain_screen(c.vt);
    if (!c.state || !c.screen) {
        shutdown();
        if (err) *err = "vterm state/screen unavailable";
        return false;
    }

    vterm_screen_set_callbacks(c.screen, &kScreenCallbacks, &c);
    vterm_screen_enable_altscreen(c.screen, 1);
    vterm_screen_enable_reflow(c.screen, 1);
    vterm_screen_set_damage_merge(c.screen, VTERM_DAMAGE_ROW);
    vterm_screen_reset(c.screen, 1);
    // Reset clears the flag, so opt in to the continuation-aware callback last.
    vterm_screen_callbacks_has_pushline4(c.screen);

    // The hard reset emits the VT default cursor properties, so reapply the
    // configured defaults afterwards. A later DECSCUSR still overrides them.
    c.cursorBlink = c.defaultBlink;
    c.modes.cursorBlink = c.defaultBlink;
    c.modes.cursorShape = c.defaultShape;

    markAllDirty();
    return true;
}

void VTermEngine::shutdown() {
    Core& c = *impl_;
    if (c.vt) vterm_free(c.vt);
    c.vt = nullptr;
    c.screen = nullptr;
    c.state = nullptr;
    c.output = nullptr;
    c.rowDirty.clear();
    c.cols = 0;
    c.rows = 0;
    c.modes = TermModes{};
    c.cursorVisible = true;
    c.cursorBlink = true;
    c.history.clear();
    c.historyBytes = 0;
    c.scrollOffset = 0;
    c.title.clear();
    c.bells = 0;
}

void VTermEngine::setScrollbackLimit(size_t bytes) {
    Core& c = *impl_;
    c.historyLimit = bytes;
    while (!c.history.empty() && c.historyBytes > c.historyLimit) {
        c.historyBytes -= historyLineBytes(c.history.front());
        c.history.pop_front();
    }
    if (bytes == 0) {
        c.history.clear();
        c.historyBytes = 0;
    }
    clampScroll(c);
}

void VTermEngine::setCursorDefaults(int shape, bool blink) {
    Core& c = *impl_;
    c.defaultShape = (shape >= 1 && shape <= 3) ? shape : 1;
    c.defaultBlink = blink;
    if (!c.vt) return;
    // Config reload: apply immediately; a later DECSCUSR still wins.
    c.modes.cursorShape = c.defaultShape;
    c.modes.cursorBlink = c.defaultBlink;
    c.cursorBlink = c.defaultBlink;
    markAllDirty();
    ++c.generation;
}

void VTermEngine::feed(std::string_view bytes) {
    Core& c = *impl_;
    if (!c.vt || !c.screen || bytes.empty()) return;
    vterm_input_write(c.vt, bytes.data(), bytes.size());
    vterm_screen_flush_damage(c.screen);
    if (anyDirty()) ++c.generation;
}

void VTermEngine::resize(int cols, int rows) {
    Core& c = *impl_;
    if (!c.vt || !c.screen) return;
    if (cols <= 0 || rows <= 0) return;
    if (cols == c.cols && rows == c.rows) return;

    vterm_set_size(c.vt, rows, cols);
    c.cols = cols;
    c.rows = rows;
    c.rowDirty.assign(static_cast<size_t>(rows), 1);
    clampScroll(c);
    markAllDirty();
    vterm_screen_flush_damage(c.screen);
    ++c.generation;
}

void VTermEngine::keyEvent(uint32_t sdlKeycode, uint16_t sdlMod,
                           bool pressed) {
    Core& c = *impl_;
    if (!c.vt || !pressed) return;

    const VTermModifier mods = toVTermMods(sdlMod);
    const VTermKey key = mapSpecialKey(sdlKeycode);
    if (key != VTERM_KEY_NONE) {
        vterm_keyboard_key(c.vt, key, mods);
        return;
    }

    // Plain printable keys arrive through SDL_EVENT_TEXT_INPUT; only the
    // modified forms (Ctrl/Alt) need to be encoded here.
    const bool hasCtrl = (sdlMod & SDL_KMOD_CTRL) != 0;
    const bool hasAlt = (sdlMod & SDL_KMOD_ALT) != 0;
    if (!hasCtrl && !hasAlt) return;

    uint32_t cp = sdlKeycode;
    if (cp >= 'A' && cp <= 'Z') cp += 0x20;
    if (cp < 0x20 || cp > 0x7e) return;
    vterm_keyboard_unichar(c.vt, cp, mods);
}

void VTermEngine::textInput(std::string_view utf8) {
    Core& c = *impl_;
    if (!c.vt || utf8.empty()) return;

    const char* p = utf8.data();
    size_t remaining = utf8.size();
    while (remaining > 0) {
        const Uint32 cp = SDL_StepUTF8(&p, &remaining);
        if (cp == 0) break;
        if (cp < 0x20 || cp == 0x7f) continue;  // C0 controls and DEL
        vterm_keyboard_unichar(c.vt, cp, VTERM_MOD_NONE);
    }
}

void VTermEngine::mouseMove(int col, int row, uint16_t sdlMod) {
    Core& c = *impl_;
    if (!c.vt) return;
    if (col < 0 || row < 0 || col >= c.cols || row >= c.rows) return;
    if (c.scrollOffset > 0) return;  // viewport is not the live screen
    vterm_mouse_move(c.vt, row, col, toVTermMods(sdlMod));
}

void VTermEngine::mouseButton(int sdlButton, bool pressed, uint16_t sdlMod) {
    Core& c = *impl_;
    if (!c.vt) return;
    if (sdlButton < 1 || sdlButton > 3) return;
    if (c.scrollOffset > 0) return;
    vterm_mouse_button(c.vt, sdlButton, pressed, toVTermMods(sdlMod));
}

void VTermEngine::mouseWheel(int steps, uint16_t sdlMod) {
    Core& c = *impl_;
    if (!c.vt || steps == 0) return;
    const int button = steps > 0 ? 4 : 5;
    const int count = std::min(steps > 0 ? steps : -steps, 10);
    for (int i = 0; i < count; ++i) {
        vterm_mouse_button(c.vt, button, true, toVTermMods(sdlMod));
        vterm_mouse_button(c.vt, button, false, toVTermMods(sdlMod));
    }
}

void VTermEngine::focusEvent(bool focused) {
    Core& c = *impl_;
    if (!c.vt || !c.state || !c.modes.focusEvents) return;
    if (focused) {
        vterm_state_focus_in(c.state);
    } else {
        vterm_state_focus_out(c.state);
    }
}

void VTermEngine::sendPaste(std::string_view text) {
    Core& c = *impl_;
    if (!c.vt) return;
    // libvterm keeps DECSET 2004 in its state but exposes no getter, and
    // modes.bracketedPaste cannot be observed through settermprop. Its own
    // paste markers therefore are the only correct way to honour the mode.
    vterm_keyboard_start_paste(c.vt);
    if (!text.empty() && c.output) c.output(text);
    vterm_keyboard_end_paste(c.vt);
}

const TermModes& VTermEngine::modes() const { return impl_->modes; }

const std::string& VTermEngine::title() const { return impl_->title; }

int VTermEngine::takeBellCount() {
    const int count = impl_->bells;
    impl_->bells = 0;
    return count;
}

int VTermEngine::cols() const { return impl_->cols; }

int VTermEngine::rows() const { return impl_->rows; }

Cell VTermEngine::cell(int x, int y) const {
    const Core& c = *impl_;
    if (!c.screen || x < 0 || x >= c.cols) {
        return blankCell();
    }

    RowRef row;
    if (!resolveRow(c, y, &row)) return blankCell();
    if (row.history) {
        return static_cast<size_t>(x) < row.history->cells.size()
                   ? row.history->cells[static_cast<size_t>(x)]
                   : blankCell();
    }

    VTermScreenCell vc{};
    if (!vterm_screen_get_cell(c.screen, VTermPos{.row = row.gridY, .col = x},
                               &vc)) {
        return blankCell();
    }
    return cellFromVTerm(vc);
}

CursorState VTermEngine::cursor() const {
    const Core& c = *impl_;
    CursorState cs;
    if (!c.state) return cs;
    VTermPos pos{};
    vterm_state_get_cursorpos(c.state, &pos);
    cs.x = pos.col;
    cs.y = pos.row;
    cs.visible = c.modes.cursorVisible && c.scrollOffset == 0;
    cs.blink = c.cursorBlink;
    cs.shape = c.modes.cursorShape;
    return cs;
}

int VTermEngine::historyLines() const {
    return static_cast<int>(impl_->history.size());
}

int VTermEngine::scrollOffset() const { return impl_->scrollOffset; }

void VTermEngine::scrollUp(int lines) {
    Core& c = *impl_;
    if (lines <= 0 || c.modes.altScreen) return;
    const int next = std::min(c.scrollOffset + lines,
                              static_cast<int>(c.history.size()));
    if (next == c.scrollOffset) return;
    c.scrollOffset = next;
    markAllDirty();
    ++c.generation;
}

void VTermEngine::scrollDown(int lines) {
    Core& c = *impl_;
    if (lines <= 0) return;
    const int next = std::max(0, c.scrollOffset - lines);
    if (next == c.scrollOffset) return;
    c.scrollOffset = next;
    markAllDirty();
    ++c.generation;
}

void VTermEngine::scrollToBottom() {
    Core& c = *impl_;
    if (c.scrollOffset == 0) return;
    c.scrollOffset = 0;
    markAllDirty();
    ++c.generation;
}

bool VTermEngine::rowWrapped(int y) const {
    const Core& c = *impl_;
    RowRef row;
    if (!c.state || !c.screen || !resolveRow(c, y, &row)) return false;
    if (row.history) return row.history->continuation;
    const VTermLineInfo* info = vterm_state_get_lineinfo(c.state, row.gridY);
    return info && info->continuation;
}

std::string VTermEngine::toUtf8(int x0, int y0, int x1, int y1) const {
    const Core& c = *impl_;
    std::string out;
    if (c.cols <= 0 || c.rows <= 0) return out;

    const SelRange range = normalizeSelection(x0, y0, x1, y1);
    const int startY = std::clamp(range.startY, 0, c.rows - 1);
    const int endY = std::clamp(range.endY, 0, c.rows - 1);
    if (range.startY < 0 && range.endY < 0) return out;
    if (range.startY >= c.rows) return out;

    std::string logical;
    for (int y = startY; y <= endY; ++y) {
        int firstX = (y == startY) ? range.startX : 0;
        int lastX = (y == endY) ? range.endX : c.cols - 1;
        firstX = std::clamp(firstX, 0, c.cols - 1);
        lastX = std::clamp(lastX, 0, c.cols - 1);

        for (int x = firstX; x <= lastX; ++x) {
            const Cell v = cell(x, y);
            if (v.isWideRight() || v.width() == 0) continue;
            appendUtf8(logical, v.cp == 0 ? ' ' : v.cp);
        }

        const bool continues = y < endY && rowWrapped(y + 1);
        if (!continues) {
            trimTrailingSpaces(logical);
            out += logical;
            if (y < endY) out.push_back('\n');
            logical.clear();
        }
    }
    return out;
}

bool VTermEngine::rowDirty(int y) const {
    const Core& c = *impl_;
    if (y < 0 || y >= c.rows) return false;
    return c.rowDirty[static_cast<size_t>(y)] != 0;
}

bool VTermEngine::anyDirty() const {
    for (uint8_t dirty : impl_->rowDirty) {
        if (dirty) return true;
    }
    return false;
}

void VTermEngine::clearDamage() {
    std::fill(impl_->rowDirty.begin(), impl_->rowDirty.end(), uint8_t{0});
}

void VTermEngine::markAllDirty() {
    std::fill(impl_->rowDirty.begin(), impl_->rowDirty.end(), uint8_t{1});
}

uint64_t VTermEngine::damageGeneration() const {
    return impl_->generation;
}

}  // namespace pt
