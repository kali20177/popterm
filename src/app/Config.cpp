#include "app/Config.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <pwd.h>
#endif

#include "core/Locale.h"
#include "core/Log.h"
#include "core/ThemeIO.h"

namespace pt {
namespace {

// ---------------------------------------------------------------------------
// Small lexer helpers for the TOML subset.
// ---------------------------------------------------------------------------

std::string trim(std::string_view in) {
    size_t a = 0;
    size_t b = in.size();
    while (a < b && std::isspace(static_cast<unsigned char>(in[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(in[b - 1]))) --b;
    return std::string(in.substr(a, b - a));
}

// Removes a trailing '#' comment, honouring quotes and backslash escapes.
std::string stripComment(std::string_view line) {
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (c == '\'') inSingle = false;
        } else if (c == '"') {
            inDouble = true;
        } else if (c == '\'') {
            inSingle = true;
        } else if (c == '#') {
            return std::string(line.substr(0, i));
        }
    }
    return std::string(line);
}

size_t findEquals(std::string_view s) {
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (c == '\'') inSingle = false;
        } else if (c == '"') {
            inDouble = true;
        } else if (c == '\'') {
            inSingle = true;
        } else if (c == '=') {
            return i;
        }
    }
    return std::string::npos;
}

int hexDigit(char c);
void appendUtf8(uint32_t codepoint, std::string* out);

void appendEscape(char escaped, std::string* out) {
    switch (escaped) {
        case 'n': out->push_back('\n'); break;
        case 't': out->push_back('\t'); break;
        case 'r': out->push_back('\r'); break;
        case 'b': out->push_back('\b'); break;
        case 'f': out->push_back('\f'); break;
        case '"': out->push_back('"'); break;
        case '\\': out->push_back('\\'); break;
        default: out->push_back(escaped); break;  // lenient
    }
}

// Parses a quoted string starting at s[i] and advances i past the closing
// quote. Supports double quotes with escapes and single-quoted literals.
bool parseQuotedAt(const std::string& s, size_t& i, std::string* out) {
    if (i >= s.size()) return false;
    const char quote = s[i];
    if (quote != '"' && quote != '\'') return false;
    ++i;
    std::string result;
    while (i < s.size()) {
        const char c = s[i++];
        if (quote == '"' && c == '\\') {
            if (i >= s.size()) return false;
            if (s[i] == 'u') {
                if (i + 4 >= s.size()) return false;
                uint32_t codepoint = 0;
                for (int digit = 0; digit < 4; ++digit) {
                    const size_t index = i + 1 + static_cast<size_t>(digit);
                    const int value = hexDigit(s[index]);
                    if (value < 0) return false;
                    codepoint = (codepoint << 4) | static_cast<uint32_t>(value);
                }
                i += 5;
                appendUtf8(codepoint, &result);
            } else {
                appendEscape(s[i++], &result);
            }
        } else if (c == quote) {
            *out = std::move(result);
            return true;
        } else {
            result.push_back(c);
        }
    }
    return false;
}

bool parseQuoted(const std::string& raw, std::string* out) {
    size_t i = 0;
    std::string result;
    if (!parseQuotedAt(raw, i, &result)) return false;
    while (i < raw.size() && std::isspace(static_cast<unsigned char>(raw[i]))) {
        ++i;
    }
    if (i != raw.size()) return false;
    *out = std::move(result);
    return true;
}

bool parseInt(const std::string& raw, long long* out) {
    if (raw.empty()) return false;
    errno = 0;
    char* end = nullptr;
    const long long v = std::strtoll(raw.c_str(), &end, 10);
    if (errno != 0 || end == raw.c_str() || *end != '\0') return false;
    *out = v;
    return true;
}

bool parseFloat(const std::string& raw, float* out) {
    if (raw.empty()) return false;
    errno = 0;
    char* end = nullptr;
    const float v = std::strtof(raw.c_str(), &end);
    if (end == raw.c_str() || *end != '\0' || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

bool parseBool(const std::string& raw, bool* out) {
    if (raw == "true") {
        *out = true;
        return true;
    }
    if (raw == "false") {
        *out = false;
        return true;
    }
    return false;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void appendUtf8(uint32_t codepoint, std::string* out) {
    if (codepoint <= 0x7F) {
        out->push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FF) {
        out->push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint <= 0xFFFF) {
        out->push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        out->push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out->push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}

bool parseColorText(const std::string& text, Color* out) {
    // #RRGGBB or #RRGGBBAA (alpha ignored, matching ThemeIO).
    if ((text.size() != 7 && text.size() != 9) || text[0] != '#') return false;
    int v[6];
    for (int i = 0; i < 6; ++i) {
        v[i] = hexDigit(text[static_cast<size_t>(i) + 1]);
        if (v[i] < 0) return false;
    }
    if (text.size() == 9 && (hexDigit(text[7]) < 0 || hexDigit(text[8]) < 0)) {
        return false;
    }
    *out = Color::rgb(static_cast<uint8_t>(v[0] * 16 + v[1]),
                      static_cast<uint8_t>(v[2] * 16 + v[3]),
                      static_cast<uint8_t>(v[4] * 16 + v[5]));
    return true;
}

bool parseColor(const std::string& raw, Color* out) {
    std::string text;
    if (!parseQuoted(raw, &text)) return false;
    return parseColorText(text, out);
}

bool parseStringArray(const std::string& raw, std::vector<std::string>* out) {
    if (raw.size() < 2 || raw.front() != '[') return false;
    size_t i = 1;
    auto skipWs = [&]() {
        while (i < raw.size() &&
               std::isspace(static_cast<unsigned char>(raw[i]))) {
            ++i;
        }
    };
    auto atEnd = [&]() {
        skipWs();
        return i == raw.size();
    };

    skipWs();
    if (i < raw.size() && raw[i] == ']') return atEnd();

    while (i < raw.size()) {
        std::string item;
        if (!parseQuotedAt(raw, i, &item)) return false;
        out->push_back(std::move(item));
        skipWs();
        if (i >= raw.size()) return false;
        if (raw[i] == ']') {
            ++i;
            return atEnd();
        }
        if (raw[i] != ',') return false;
        ++i;
        skipWs();
        if (i < raw.size() && raw[i] == ']') {  // trailing comma
            ++i;
            return atEnd();
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// Multi-line array support.
// ---------------------------------------------------------------------------

struct LogicalLine {
    std::string text;
    int number = 0;
};

// Net '[' minus ']' on a line, ignoring quoted strings and comments.
int bracketBalance(std::string_view line) {
    int depth = 0;
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (c == '\'') inSingle = false;
        } else if (c == '#') {
            break;
        } else if (c == '"') {
            inDouble = true;
        } else if (c == '\'') {
            inSingle = true;
        } else if (c == '[') {
            ++depth;
        } else if (c == ']') {
            --depth;
        }
    }
    return depth;
}

// Joins physical lines while a `key = [ ... ]` value is still open, so arrays
// may span lines (a common formatting for theme.palette). Comments are dropped
// only from the lines folded into the logical line; number tracks the first
// physical line for error messages.
std::vector<LogicalLine> logicalLines(const std::string& content) {
    std::vector<LogicalLine> out;
    std::istringstream in(content);
    std::string line;
    int lineNo = 0;
    bool collecting = false;
    int pendingNo = 0;
    int depth = 0;
    std::string pending;

    while (std::getline(in, line)) {
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string noComment = stripComment(line);

        if (collecting) {
            const std::string part = trim(noComment);
            if (!part.empty()) {
                if (!pending.empty()) pending.push_back(' ');
                pending += part;
            }
            depth += bracketBalance(noComment);
            if (depth <= 0) {
                out.push_back({pending, pendingNo});
                collecting = false;
                pending.clear();
            }
            continue;
        }

        const size_t equals = findEquals(noComment);
        if (equals != std::string::npos) {
            const std::string value =
                trim(std::string_view(noComment).substr(equals + 1));
            if (!value.empty() && value.front() == '[') {
                const int delta = bracketBalance(noComment);
                if (delta > 0) {
                    collecting = true;
                    pending = trim(noComment);
                    pendingNo = lineNo;
                    depth = delta;
                    continue;
                }
            }
        }
        out.push_back({line, lineNo});
    }
    if (collecting) out.push_back({pending, pendingNo});
    return out;
}

// ---------------------------------------------------------------------------
// Config sections.
// ---------------------------------------------------------------------------

enum class Section {
    Unknown,
    App,
    Window,
    Font,
    Term,
    Keys,
    Theme,
    ColorsPrimary,
    ColorsNormal,
    ColorsBright,
    ColorsCursor,
    ColorsSelection,
    Tabs,
    Misc
};

Section sectionFromName(const std::string& name) {
    if (name == "app") return Section::App;
    if (name == "window") return Section::Window;
    if (name == "font") return Section::Font;
    if (name == "term") return Section::Term;
    if (name == "keys") return Section::Keys;
    if (name == "theme") return Section::Theme;
    // Alacritty colour blocks can be pasted verbatim.
    if (name == "colors.primary") return Section::ColorsPrimary;
    if (name == "colors.normal") return Section::ColorsNormal;
    if (name == "colors.bright") return Section::ColorsBright;
    if (name == "colors.cursor") return Section::ColorsCursor;
    if (name == "colors.selection") return Section::ColorsSelection;
    if (name == "tabs") return Section::Tabs;
    if (name == "misc") return Section::Misc;
    return Section::Unknown;
}

bool placementFromString(const std::string& s, PlacementMode* out) {
    if (s == "center") {
        *out = PlacementMode::Center;
    } else if (s == "cursor-screen") {
        *out = PlacementMode::CursorScreen;
    } else if (s == "dropdown-top") {
        *out = PlacementMode::DropDownTop;
    } else if (s == "bottom") {
        *out = PlacementMode::SlideFromBottom;
    } else if (s == "left") {
        *out = PlacementMode::SlideFromLeft;
    } else if (s == "right") {
        *out = PlacementMode::SlideFromRight;
    } else {
        return false;
    }
    return true;
}

bool easeFromString(const std::string& s, Ease* out) {
    if (s == "linear") {
        *out = Ease::Linear;
    } else if (s == "outcubic") {
        *out = Ease::OutCubic;
    } else if (s == "outquint") {
        *out = Ease::OutQuint;
    } else if (s == "inoutcubic") {
        *out = Ease::InOutCubic;
    } else if (s == "outback") {
        *out = Ease::OutBack;
    } else {
        return false;
    }
    return true;
}

// Returns true and fills *value for a quoted string.
bool stringValue(const std::string& raw, std::string* value,
                 std::string* error, const char* what) {
    if (!parseQuoted(raw, value)) {
        *error = std::string("expected a quoted string for ") + what;
        return false;
    }
    return true;
}

// Alacritty allows CellForeground / CellBackground as "use the theme default"
// in colour entries; everything else is #RRGGBB or #RRGGBBAA. Sentinels stay
// as sentinels until the renderer resolves them, so their result never depends
// on where in the file the block appears.
bool themeColorValue(const std::string& raw, Color* out, std::string* error,
                     const std::string& what) {
    std::string text;
    if (!parseQuoted(raw, &text)) {
        *error = "expected a quoted colour for " + what;
        return false;
    }
    if (text == "CellForeground") {
        *out = Color::defaultFg();
        return true;
    }
    if (text == "CellBackground") {
        *out = Color::defaultBg();
        return true;
    }
    Color color;
    if (!parseColorText(text, &color)) {
        *error = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for " + what;
        return false;
    }
    *out = color;
    return true;
}

bool ansiColorIndex(const std::string& key, bool bright, int* index) {
    static const char* const kNames[8] = {"black", "red",     "green",
                                          "yellow", "blue",   "magenta",
                                          "cyan",  "white"};
    for (int i = 0; i < 8; ++i) {
        if (key == kNames[i]) {
            *index = (bright ? 8 : 0) + i;
            return true;
        }
    }
    return false;
}

// [colors.*] blocks copied from Alacritty map straight onto the theme. The
// value is parsed before the target is touched so a bad entry never applies
// partially.
void applyColorsKey(Config& cfg, Section section, const std::string& key,
                    const std::string& raw, std::string* error) {
    Color* target = nullptr;
    std::string what;
    switch (section) {
        case Section::ColorsPrimary:
            if (key == "background") {
                target = &cfg.theme.defaultBg;
                what = "colors.primary.background";
            } else if (key == "foreground") {
                target = &cfg.theme.defaultFg;
                what = "colors.primary.foreground";
            }
            break;
        case Section::ColorsCursor:
            if (key == "cursor") {
                target = &cfg.theme.cursor;
                what = "colors.cursor.cursor";
            }
            break;
        case Section::ColorsSelection:
            if (key == "background") {
                target = &cfg.theme.selection;
                what = "colors.selection.background";
            }
            break;
        case Section::ColorsNormal:
        case Section::ColorsBright: {
            const bool bright = section == Section::ColorsBright;
            int index = 0;
            if (!ansiColorIndex(key, bright, &index)) break;
            target = &cfg.theme.palette[index];
            what = std::string(bright ? "colors.bright." : "colors.normal.") +
                   key;
            break;
        }
        default:
            break;
    }
    if (!target) return;  // unknown colour keys are ignored on purpose

    Color parsed;
    if (!themeColorValue(raw, &parsed, error, what)) return;
    *target = parsed;
}

void applyKey(Config& cfg, Section section, const std::string& key,
              const std::string& raw, bool themeFromFile, std::string* error) {
    long long iv = 0;
    float fv = 0.0f;
    bool bv = false;
    std::string sv;

    switch (section) {
        case Section::App:
            if (key == "prewarm") {
                if (parseBool(raw, &bv)) {
                    cfg.prewarm = bv;
                } else {
                    *error = "expected true/false for app.prewarm";
                }
            } else if (key == "hide_on_focus_loss") {
                if (parseBool(raw, &bv)) {
                    cfg.hideOnFocusLoss = bv;
                } else {
                    *error = "expected true/false for app.hide_on_focus_loss";
                }
            } else if (key == "quit_on_shell_exit") {
                if (parseBool(raw, &bv)) {
                    cfg.quitOnShellExit = bv;
                } else {
                    *error = "expected true/false for app.quit_on_shell_exit";
                }
            } else if (key == "hide_delay_ms") {
                if (parseInt(raw, &iv) && iv >= 0 && iv <= 10000) {
                    cfg.hideDelayMs = static_cast<int>(iv);
                } else {
                    *error = "expected 0..10000 for app.hide_delay_ms";
                }
            } else if (key == "language") {
                if (stringValue(raw, &sv, error, "app.language")) {
                    // Accept the same spellings as Locale::resolveUiLanguage
                    // and store the canonical "auto"/"zh"/"en" value.
                    const std::string canonical =
                        canonicalUiLanguageSetting(sv);
                    if (!canonical.empty()) {
                        cfg.language = canonical;
                    } else {
                        *error = "expected auto|zh|en (or a Chinese/English "
                                 "locale name) for app.language";
                    }
                }
            }
            break;

        case Section::Window:
            if (key == "width") {
                if (parseInt(raw, &iv) && iv >= 1 && iv <= 100000) {
                    cfg.window.widthPx = static_cast<int>(iv);
                } else {
                    *error = "expected a positive integer for window.width";
                }
            } else if (key == "height") {
                if (parseInt(raw, &iv) && iv >= 1 && iv <= 100000) {
                    cfg.window.heightPx = static_cast<int>(iv);
                } else {
                    *error = "expected a positive integer for window.height";
                }
            } else if (key == "placement") {
                if (stringValue(raw, &sv, error, "window.placement") &&
                    placementFromString(sv, &cfg.window.placement)) {
                    // applied
                } else if (error->empty()) {
                    *error = "invalid window.placement (center|cursor-screen|"
                             "dropdown-top|bottom|left|right)";
                }
            } else if (key == "margin") {
                if (parseInt(raw, &iv) && iv >= 0 && iv <= 10000) {
                    cfg.window.marginPx = static_cast<int>(iv);
                } else {
                    *error =
                        "expected a non-negative integer for window.margin";
                }
            } else if (key == "screen_padding") {
                if (parseInt(raw, &iv) && iv >= 0 && iv <= 10000) {
                    cfg.window.screenPaddingPx = static_cast<int>(iv);
                } else {
                    *error = "expected a non-negative integer for "
                             "window.screen_padding";
                }
            } else if (key == "opacity") {
                if (parseFloat(raw, &fv) && fv >= 0.0f && fv <= 1.0f) {
                    cfg.window.opacity = fv;
                } else {
                    *error = "expected a number in [0, 1] for window.opacity";
                }
            } else if (key == "always_on_top") {
                if (parseBool(raw, &bv)) {
                    cfg.window.alwaysOnTop = bv;
                } else {
                    *error = "expected true/false for window.always_on_top";
                }
            } else if (key == "animate") {
                if (parseBool(raw, &bv)) {
                    cfg.window.animation.enabled = bv;
                } else {
                    *error = "expected true/false for window.animate";
                }
            } else if (key == "duration_ms") {
                if (parseInt(raw, &iv) && iv >= 0 && iv <= 10000) {
                    cfg.window.animation.durationMs = static_cast<int>(iv);
                } else {
                    *error = "expected a non-negative integer for "
                             "window.duration_ms";
                }
            } else if (key == "ease") {
                if (stringValue(raw, &sv, error, "window.ease") &&
                    easeFromString(sv, &cfg.window.animation.ease)) {
                    // applied
                } else if (error->empty()) {
                    *error = "invalid window.ease (linear|outcubic|outquint|"
                             "inoutcubic|outback)";
                }
            } else if (key == "corner_radius") {
                if (parseInt(raw, &iv) && iv >= 0 && iv <= 64) {
                    cfg.window.cornerRadiusPx = static_cast<int>(iv);
                } else {
                    *error = "expected 0..64 for window.corner_radius";
                }
            } else if (key == "shadow") {
                if (parseBool(raw, &bv)) {
                    cfg.window.shadow = bv;
                } else {
                    *error = "expected true/false for window.shadow";
                }
            }
            break;

        case Section::Font:
            if (key == "path") {
                stringValue(raw, &sv, error, "font.path");
                if (error->empty()) cfg.font.path = sv;
            } else if (key == "size") {
                if (parseInt(raw, &iv) && iv >= 1 && iv <= 1024) {
                    cfg.font.px = static_cast<int>(iv);
                } else {
                    *error = "expected a positive integer for font.size";
                }
            } else if (key == "line_height") {
                if (parseFloat(raw, &fv) && fv > 0.0f && fv <= 10.0f) {
                    cfg.font.lineHeight = fv;
                } else {
                    *error = "expected a positive number for font.line_height";
                }
            }
            break;

        case Section::Term:
            if (key == "shell") {
                stringValue(raw, &sv, error, "term.shell");
                if (error->empty()) cfg.shell = sv;
            } else if (key == "scrollback_bytes") {
                if (parseInt(raw, &iv) && iv >= 0 && iv <= 0x7FFFFFFF) {
                    cfg.scrollbackBytes = static_cast<int>(iv);
                } else {
                    *error = "expected a non-negative integer for "
                             "term.scrollback_bytes";
                }
            } else if (key == "cursor_style") {
                if (stringValue(raw, &sv, error, "term.cursor_style")) {
                    if (sv == "block") {
                        cfg.cursorShape = 1;
                    } else if (sv == "underline") {
                        cfg.cursorShape = 2;
                    } else if (sv == "bar") {
                        cfg.cursorShape = 3;
                    } else {
                        *error = "expected block|underline|bar for "
                                 "term.cursor_style";
                    }
                }
            } else if (key == "cursor_blink") {
                if (parseBool(raw, &bv)) {
                    cfg.cursorBlink = bv;
                } else {
                    *error = "expected true/false for term.cursor_blink";
                }
            } else if (key == "bell") {
                if (stringValue(raw, &sv, error, "term.bell")) {
                    if (sv == "visual") {
                        cfg.bell = BellMode::Visual;
                    } else if (sv == "audible") {
                        cfg.bell = BellMode::Audible;
                    } else if (sv == "off") {
                        cfg.bell = BellMode::Off;
                    } else {
                        *error = "expected visual|audible|off for term.bell";
                    }
                }
            }
            break;

        case Section::Keys:
            if (key == "hotkey") {
                stringValue(raw, &sv, error, "keys.hotkey");
                if (error->empty()) cfg.hotkey = sv;
            } else if (key == "scroll_up") {
                stringValue(raw, &sv, error, "keys.scroll_up");
                if (error->empty()) cfg.keyScrollUp = sv;
            } else if (key == "scroll_down") {
                stringValue(raw, &sv, error, "keys.scroll_down");
                if (error->empty()) cfg.keyScrollDown = sv;
            } else if (key == "page_up") {
                stringValue(raw, &sv, error, "keys.page_up");
                if (error->empty()) cfg.keyPageUp = sv;
            } else if (key == "page_down") {
                stringValue(raw, &sv, error, "keys.page_down");
                if (error->empty()) cfg.keyPageDown = sv;
            } else if (key == "scroll_top") {
                stringValue(raw, &sv, error, "keys.scroll_top");
                if (error->empty()) cfg.keyScrollTop = sv;
            } else if (key == "scroll_bottom") {
                stringValue(raw, &sv, error, "keys.scroll_bottom");
                if (error->empty()) cfg.keyScrollBottom = sv;
            } else if (key == "copy") {
                stringValue(raw, &sv, error, "keys.copy");
                if (error->empty()) cfg.keyCopy = sv;
            } else if (key == "paste") {
                stringValue(raw, &sv, error, "keys.paste");
                if (error->empty()) cfg.keyPaste = sv;
            } else if (key == "settings") {
                stringValue(raw, &sv, error, "keys.settings");
                if (error->empty()) cfg.keySettings = sv;
            } else if (key == "new_tab") {
                stringValue(raw, &sv, error, "keys.new_tab");
                if (error->empty()) cfg.keyNewTab = sv;
            } else if (key == "close_tab") {
                stringValue(raw, &sv, error, "keys.close_tab");
                if (error->empty()) cfg.keyCloseTab = sv;
            } else if (key == "next_tab") {
                stringValue(raw, &sv, error, "keys.next_tab");
                if (error->empty()) cfg.keyNextTab = sv;
            } else if (key == "prev_tab") {
                stringValue(raw, &sv, error, "keys.prev_tab");
                if (error->empty()) cfg.keyPrevTab = sv;
            }
            break;

        case Section::Theme: {
            Color color;
            if (key == "name") {
                if (stringValue(raw, &sv, error, "theme.name")) {
                    if (sv.empty()) {
                        if (!themeFromFile) cfg.themeName.clear();
                    } else if (const int index = findThemePreset(sv);
                               index >= 0) {
                        if (!themeFromFile) {
                            cfg.themeName = themePresetSlug(index);
                        }
                    } else {
                        // A typo must not discard the whole file; the base
                        // theme applied by the pre-scan (or the default) stays
                        // and no unknown slug is stored for diff to rewrite.
                        logWarn("config: unknown theme '%s'%s", sv.c_str(),
                                themeFromFile
                                    ? " (ignored; theme.file is active)"
                                    : "; keeping the current theme");
                    }
                }
            } else if (key == "file") {
                // The pre-scan already loaded the file (or warned and left the
                // preset/default in place). Only syntax errors are reported
                // here; themeFile is never set for a file that failed.
                if (!parseQuoted(raw, &sv)) {
                    *error = "expected a quoted string for theme.file";
                }
            } else if (key == "background") {
                if (parseColor(raw, &color)) {
                    cfg.theme.defaultBg = color;
                } else {
                    *error = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for "
                             "theme.background";
                }
            } else if (key == "foreground") {
                if (parseColor(raw, &color)) {
                    cfg.theme.defaultFg = color;
                } else {
                    *error = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for "
                             "theme.foreground";
                }
            } else if (key == "cursor") {
                if (parseColor(raw, &color)) {
                    cfg.theme.cursor = color;
                } else {
                    *error = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for "
                             "theme.cursor";
                }
            } else if (key == "selection") {
                if (parseColor(raw, &color)) {
                    cfg.theme.selection = color;
                } else {
                    *error = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for "
                             "theme.selection";
                }
            } else if (key == "palette") {
                std::vector<std::string> items;
                if (!parseStringArray(raw, &items)) {
                    *error = "expected an array of \"#RRGGBB\" strings for "
                             "theme.palette";
                    break;
                }
                const size_t count = std::min<size_t>(items.size(), 256);
                if (items.size() > 256) {
                    logWarn("config: theme.palette has %zu entries; using the "
                            "first 256",
                            items.size());
                }
                // Parse everything before committing so a bad entry does not
                // leave the first half of the palette applied.
                Color parsed[256];
                bool valid = true;
                for (size_t i = 0; i < count; ++i) {
                    if (!parseColorText(items[i], &parsed[i])) {
                        *error = "invalid colour in theme.palette at index " +
                                 std::to_string(i);
                        valid = false;
                        break;
                    }
                }
                if (!valid) break;
                for (size_t i = 0; i < count; ++i) {
                    cfg.theme.palette[i] = parsed[i];
                }
            }
            break;
        }

        case Section::ColorsPrimary:
        case Section::ColorsNormal:
        case Section::ColorsBright:
        case Section::ColorsCursor:
        case Section::ColorsSelection:
            applyColorsKey(cfg, section, key, raw, error);
            break;

        case Section::Tabs:
            if (key == "show") {
                if (parseBool(raw, &bv)) {
                    cfg.showTabBar = bv;
                } else {
                    *error = "expected true/false for tabs.show";
                }
            } else if (key == "height") {
                if (parseInt(raw, &iv) && iv >= 0 && iv <= 200) {
                    cfg.tabBarHeightPx = static_cast<int>(iv);
                } else {
                    *error = "expected 0..200 for tabs.height";
                }
            }
            break;

        case Section::Misc:
            if (key == "padding") {
                if (parseInt(raw, &iv) && iv >= 0 && iv <= 10000) {
                    cfg.paddingPx = static_cast<int>(iv);
                } else {
                    *error = "expected a non-negative integer for misc.padding";
                }
            }
            break;

        case Section::Unknown:
            break;  // unknown sections/keys are ignored on purpose
    }
}

// Expands "~" and "~user" in a theme path. Relative paths are left alone; the
// caller resolves them against the config file's directory.
std::string expandHomePath(const std::string& path) {
    if (path.empty() || path.front() != '~') return path;
#if defined(__unix__) || defined(__APPLE__)
    if (path.size() == 1 || path[1] == '/') {
        if (const char* home = std::getenv("HOME")) {
            if (*home != '\0') return std::string(home) + path.substr(1);
        }
        return path;
    }
    const size_t slash = path.find('/');
    const std::string user =
        path.substr(1, slash == std::string::npos ? std::string::npos
                                                  : slash - 1);
    if (!user.empty()) {
        if (const passwd* pw = getpwnam(user.c_str())) {
            if (pw->pw_dir && *pw->pw_dir) {
                return std::string(pw->pw_dir) +
                       (slash == std::string::npos ? "" : path.substr(slash));
            }
        }
    }
#endif
    return path;
}

}  // namespace

std::string Config::defaultPath() {
    if (const char* overridePath = std::getenv("POPTERM_CONFIG")) {
        if (*overridePath != '\0') return overridePath;
    }

#ifdef __APPLE__
    if (const char* home = std::getenv("HOME")) {
        if (*home != '\0') {
            return std::string(home) +
                   "/Library/Application Support/popterm/config.toml";
        }
    }
    return "/tmp/popterm/config.toml";
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME")) {
        if (*xdg != '\0') return std::string(xdg) + "/popterm/config.toml";
    }
    if (const char* home = std::getenv("HOME")) {
        if (*home != '\0') {
            return std::string(home) + "/.config/popterm/config.toml";
        }
    }
    return "/tmp/popterm/config.toml";
#endif
}

Config Config::load(const std::string& path, std::string* err) {
    Config cfg;
    cfg.theme = makeDefaultTheme();
    cfg.path = path;
    if (err) err->clear();

    logInfo("config: path %s", path.empty() ? "(none)" : path.c_str());

    if (path.empty()) return cfg;

    std::ifstream file(path, std::ios::binary);
    if (!file) {
        // Not an error: first run with no config file.
        logInfo("config: %s not found, using defaults", path.c_str());
        return cfg;
    }

    std::string content((std::istreambuf_iterator<char>(file)),
                        std::istreambuf_iterator<char>());
    if (content.size() >= 3 && content.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        content.erase(0, 3);  // UTF-8 BOM
    }

    const std::vector<LogicalLine> lines = logicalLines(content);

    // Theme base first: [theme] name/file are applied before the line-by-line
    // pass, so explicit colours and [colors.*] blocks override them no matter
    // where they appear in the file. This is what makes a pasted Alacritty
    // colour block win over the selected preset.
    bool themeFromFile = false;
    {
        std::string nameSetting;
        std::string fileSetting;
        Section scanSection = Section::Unknown;
        for (const LogicalLine& logical : lines) {
            const std::string line = trim(stripComment(logical.text));
            if (line.empty()) continue;
            if (line.front() == '[') {
                const size_t close = line.find(']');
                if (close == std::string::npos) continue;
                scanSection =
                    sectionFromName(trim(line.substr(1, close - 1)));
                continue;
            }
            if (scanSection != Section::Theme) continue;
            const size_t equals = findEquals(line);
            if (equals == std::string::npos) continue;
            const std::string key = trim(line.substr(0, equals));
            const std::string raw = trim(line.substr(equals + 1));
            std::string value;
            if (key == "name" && parseQuoted(raw, &value)) {
                nameSetting = value;
            } else if (key == "file" && parseQuoted(raw, &value)) {
                fileSetting = value;
            }
        }

        // Documented precedence: preset name, then an external theme file,
        // then explicit [theme]/[colors.*] values (applied by the main pass).
        if (!nameSetting.empty()) {
            const int index = findThemePreset(nameSetting);
            if (index >= 0) {
                applyThemePreset(index, &cfg.theme);
                cfg.themeName = themePresetSlug(index);
            }
            // Unknown names are warned about by the main pass; the default
            // theme stays and no unknown slug is stored.
        }

        if (!fileSetting.empty()) {
            std::string resolved = expandHomePath(fileSetting);
            if (!resolved.empty() && resolved.front() != '/' &&
                resolved.front() != '~' && !path.empty()) {
                resolved =
                    (std::filesystem::path(path).parent_path() / resolved)
                        .string();
            }
            ThemeScheme scheme;
            std::string themeErr;
            if (loadThemeFile(resolved, &scheme, &themeErr)) {
                cfg.theme = scheme.theme;
                cfg.themeFile = fileSetting;
                cfg.themeName.clear();
                themeFromFile = true;
                if (scheme.name.empty()) {
                    logInfo("config: theme loaded from %s", resolved.c_str());
                } else {
                    logInfo("config: theme '%s' loaded from %s",
                            scheme.name.c_str(), resolved.c_str());
                }
            } else {
                // Leave themeFile empty: a file that did not load must never be
                // presented as the active theme.
                logWarn("config: theme file %s: %s", resolved.c_str(),
                        themeErr.c_str());
            }
        }
    }

    // Per-key error handling: report the first/collected problems in err and
    // keep every valid entry. A bad value is never applied partially.
    auto report = [&](int lineNo, const std::string& msg) {
        if (!err) return;
        if (!err->empty()) *err += "; ";
        *err += "line " + std::to_string(lineNo) + ": " + msg;
    };

    Section section = Section::Unknown;
    for (const LogicalLine& logical : lines) {
        const std::string text = trim(stripComment(logical.text));
        if (text.empty()) continue;

        if (text.front() == '[') {
            if (text.size() < 2 || text.back() != ']') {
                report(logical.number, "unterminated section header");
                section = Section::Unknown;
                continue;
            }
            section = sectionFromName(
                trim(std::string_view(text).substr(1, text.size() - 2)));
            continue;
        }

        const size_t eq = findEquals(text);
        if (eq == std::string::npos) {
            report(logical.number, "expected 'key = value'");
            continue;
        }

        const std::string key = trim(std::string_view(text).substr(0, eq));
        const std::string value = trim(std::string_view(text).substr(eq + 1));
        if (key.empty()) {
            report(logical.number, "empty key");
            continue;
        }
        if (value.empty()) {
            report(logical.number, "missing value for '" + key + "'");
            continue;
        }

        std::string keyError;
        applyKey(cfg, section, key, value, themeFromFile, &keyError);
        if (!keyError.empty()) report(logical.number, keyError);
    }

    return cfg;
}

namespace {

// Splits "section.key"; returns false when there is no dot.
bool splitSectionKey(const std::string& entry, std::string* section,
                     std::string* key) {
    const size_t dot = entry.find('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= entry.size()) {
        return false;
    }
    *section = entry.substr(0, dot);
    *key = entry.substr(dot + 1);
    return true;
}

// Returns the key of a `key = value` line, or empty for headers/other lines.
std::string keyOfLine(const std::string& line) {
    const std::string text = trim(stripComment(line));
    if (text.empty() || text.front() == '[') return {};
    const size_t eq = findEquals(text);
    if (eq == std::string::npos) return {};
    return trim(std::string_view(text).substr(0, eq));
}

std::string sectionOfLine(const std::string& line) {
    const std::string text = trim(stripComment(line));
    if (text.size() < 2 || text.front() != '[' || text.back() != ']') {
        return {};
    }
    return trim(std::string_view(text).substr(1, text.size() - 2));
}

// Byte offset of the inline comment on a line, or npos. Quoted '#' is ignored.
size_t commentIndex(const std::string& line) {
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (c == '\'') inSingle = false;
        } else if (c == '"') {
            inDouble = true;
        } else if (c == '\'') {
            inSingle = true;
        } else if (c == '#') {
            return i;
        }
    }
    return std::string::npos;
}

// True when the line's value starts an array that is still open (multi-line).
bool arrayValueOpen(const std::string& line) {
    const std::string text = stripComment(line);
    const size_t equals = findEquals(text);
    if (equals == std::string::npos) return false;
    const std::string value =
        trim(std::string_view(text).substr(equals + 1));
    return !value.empty() && value.front() == '[' && bracketBalance(text) > 0;
}

}  // namespace

bool Config::patchFile(
    const std::string& path,
    const std::vector<std::pair<std::string, std::string>>& updates,
    std::string* err) {
    if (path.empty()) {
        if (err) *err = "no config path";
        return false;
    }

    std::string content;
    {
        std::ifstream file(path, std::ios::binary);
        if (file) {
            content.assign(std::istreambuf_iterator<char>(file),
                           std::istreambuf_iterator<char>());
        }
    }
    const bool crlf = content.find("\r\n") != std::string::npos;
    bool hadBom = false;
    if (content.size() >= 3 && content.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        content.erase(0, 3);
        hadBom = true;
    }

    std::vector<std::string> lines;
    {
        std::istringstream in(content);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines.push_back(line);
        }
    }
    if (lines.empty()) lines.push_back("# popterm configuration");

    for (const auto& [entry, value] : updates) {
        std::string section;
        std::string keyName;
        if (!splitSectionKey(entry, &section, &keyName)) {
            if (err) *err = "bad config key: " + entry;
            return false;
        }

        // Locate the key, tracking the active section as we scan.
        std::string current;
        size_t matching = std::string::npos;
        size_t sectionHeader = std::string::npos;
        size_t sectionLast = std::string::npos;
        for (size_t i = 0; i < lines.size(); ++i) {
            const std::string header = sectionOfLine(lines[i]);
            if (!header.empty()) current = header;
            if (current != section) continue;
            if (header == section && i != sectionHeader) sectionHeader = i;
            if (!trim(lines[i]).empty()) sectionLast = i;
            if (keyOfLine(lines[i]) == keyName) matching = i;
        }

        if (matching != std::string::npos) {
            // Preserve the original indentation and any inline comment.
            std::string suffix;
            const size_t comment = commentIndex(lines[matching]);
            if (comment != std::string::npos) {
                size_t spaces = comment;
                while (spaces > 0 && (lines[matching][spaces - 1] == ' ' ||
                                      lines[matching][spaces - 1] == '\t')) {
                    --spaces;
                }
                suffix = spaces == 0
                             ? " " + lines[matching].substr(comment)
                             : lines[matching].substr(spaces);
            }

            // Replacing a multi-line array drops its continuation lines.
            if (arrayValueOpen(lines[matching])) {
                int depth = bracketBalance(stripComment(lines[matching]));
                size_t end = matching;
                while (depth > 0 && end + 1 < lines.size()) {
                    ++end;
                    depth += bracketBalance(stripComment(lines[end]));
                }
                lines.erase(
                    lines.begin() +
                        static_cast<std::ptrdiff_t>(matching + 1),
                    lines.begin() + static_cast<std::ptrdiff_t>(end + 1));
            }

            const size_t indent = lines[matching].find_first_not_of(" \t");
            const std::string prefix =
                indent == std::string::npos ? ""
                                            : lines[matching].substr(0, indent);
            lines[matching] = prefix + keyName + " = " + value + suffix;
            continue;
        }

        if (sectionHeader == std::string::npos) {
            if (!lines.empty() && !trim(lines.back()).empty()) lines.push_back("");
            lines.push_back("[" + section + "]");
            lines.push_back(keyName + " = " + value);
            continue;
        }

        // Append inside the section, after its last non-empty line.
        const size_t insertAt =
            sectionLast == std::string::npos ? sectionHeader + 1
                                             : sectionLast + 1;
        lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insertAt),
                     keyName + " = " + value);
    }

    // Create the parent directory when the config file does not exist yet.
    std::error_code ec;
    const std::filesystem::path target(path);
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
    }

    const std::string tmp = path + ".tmp";
    const char* eol = crlf ? "\r\n" : "\n";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (err) *err = "cannot write " + tmp;
            return false;
        }
        if (hadBom) out << "\xEF\xBB\xBF";
        for (const std::string& line : lines) out << line << eol;
        out.flush();
        if (!out) {
            if (err) *err = "write failed: " + tmp;
            return false;
        }
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        if (err) *err = std::string("rename failed: ") + std::strerror(errno);
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

namespace {

std::string quoteStr(const std::string& s) {
    std::string out = "\"";
    for (const unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    char escape[8];
                    std::snprintf(escape, sizeof(escape), "\\u%04X",
                                  static_cast<unsigned>(c));
                    out += escape;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string boolStr(bool v) { return v ? "true" : "false"; }

std::string intStr(long long v) { return std::to_string(v); }

std::string floatStr(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3g", static_cast<double>(v));
    return buf;
}

uint32_t resolveThemeRgb(const Color& color, const Theme& theme, int depth = 0) {
    switch (color.kind()) {
        case Color::kRgb:
            return color.rgbValue();
        case Color::kDefaultFg:
            return depth < 4 ? resolveThemeRgb(theme.defaultFg, theme, depth + 1)
                             : 0;
        case Color::kDefaultBg:
            return depth < 4 ? resolveThemeRgb(theme.defaultBg, theme, depth + 1)
                             : 0;
        case Color::kPalette: {
            const Color& entry = theme.palette[color.index() & 0xFFu];
            // A palette entry pointing at itself would recurse forever.
            if (entry.kind() == Color::kPalette &&
                entry.index() == color.index()) {
                return 0;
            }
            return depth < 4 ? resolveThemeRgb(entry, theme, depth + 1) : 0;
        }
    }
    return 0;
}

std::string colorStr(const Color& c, const Theme& theme) {
    const uint32_t rgb = resolveThemeRgb(c, theme);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "\"#%02x%02x%02x\"",
                  static_cast<unsigned>((rgb >> 16) & 0xFFu),
                  static_cast<unsigned>((rgb >> 8) & 0xFFu),
                  static_cast<unsigned>(rgb & 0xFFu));
    return buf;
}

const char* placementName(PlacementMode p) {
    switch (p) {
        case PlacementMode::Center: return "center";
        case PlacementMode::CursorScreen: return "cursor-screen";
        case PlacementMode::DropDownTop: return "dropdown-top";
        case PlacementMode::SlideFromBottom: return "bottom";
        case PlacementMode::SlideFromLeft: return "left";
        case PlacementMode::SlideFromRight: return "right";
    }
    return "center";
}

const char* easeName(Ease e) {
    switch (e) {
        case Ease::Linear: return "linear";
        case Ease::OutCubic: return "outcubic";
        case Ease::OutQuint: return "outquint";
        case Ease::InOutCubic: return "inoutcubic";
        case Ease::OutBack: return "outback";
    }
    return "outcubic";
}

const char* cursorStyleName(int shape) {
    if (shape == 2) return "underline";
    if (shape == 3) return "bar";
    return "block";
}

const char* bellName(BellMode mode) {
    switch (mode) {
        case BellMode::Visual: return "visual";
        case BellMode::Audible: return "audible";
        case BellMode::Off: return "off";
    }
    return "visual";
}

}  // namespace

std::vector<std::pair<std::string, std::string>> Config::diff(
    const Config& base) const {
    std::vector<std::pair<std::string, std::string>> out;
    auto add = [&out](const char* key, std::string value) {
        out.emplace_back(key, std::move(value));
    };

    if (prewarm != base.prewarm) add("app.prewarm", boolStr(prewarm));
    if (language != base.language) {
        add("app.language", quoteStr(language));
    }
    if (hideOnFocusLoss != base.hideOnFocusLoss) {
        add("app.hide_on_focus_loss", boolStr(hideOnFocusLoss));
    }
    if (hideDelayMs != base.hideDelayMs) {
        add("app.hide_delay_ms", intStr(hideDelayMs));
    }
    if (quitOnShellExit != base.quitOnShellExit) {
        add("app.quit_on_shell_exit", boolStr(quitOnShellExit));
    }

    if (window.placement != base.window.placement) {
        add("window.placement", quoteStr(placementName(window.placement)));
    }
    if (window.widthPx != base.window.widthPx) {
        add("window.width", intStr(window.widthPx));
    }
    if (window.heightPx != base.window.heightPx) {
        add("window.height", intStr(window.heightPx));
    }
    if (window.marginPx != base.window.marginPx) {
        add("window.margin", intStr(window.marginPx));
    }
    if (window.screenPaddingPx != base.window.screenPaddingPx) {
        add("window.screen_padding", intStr(window.screenPaddingPx));
    }
    if (window.opacity != base.window.opacity) {
        add("window.opacity", floatStr(window.opacity));
    }
    if (window.alwaysOnTop != base.window.alwaysOnTop) {
        add("window.always_on_top", boolStr(window.alwaysOnTop));
    }
    if (window.animation.enabled != base.window.animation.enabled) {
        add("window.animate", boolStr(window.animation.enabled));
    }
    if (window.animation.durationMs != base.window.animation.durationMs) {
        add("window.duration_ms", intStr(window.animation.durationMs));
    }
    if (window.animation.ease != base.window.animation.ease) {
        add("window.ease", quoteStr(easeName(window.animation.ease)));
    }
    if (window.cornerRadiusPx != base.window.cornerRadiusPx) {
        add("window.corner_radius", intStr(window.cornerRadiusPx));
    }
    if (window.shadow != base.window.shadow) {
        add("window.shadow", boolStr(window.shadow));
    }

    if (font.path != base.font.path) {
        add("font.path", quoteStr(font.path));
    }
    if (font.px != base.font.px) add("font.size", intStr(font.px));
    if (font.lineHeight != base.font.lineHeight) {
        add("font.line_height", floatStr(font.lineHeight));
    }

    if (shell != base.shell) add("term.shell", quoteStr(shell));
    if (scrollbackBytes != base.scrollbackBytes) {
        add("term.scrollback_bytes", intStr(scrollbackBytes));
    }
    if (cursorShape != base.cursorShape) {
        add("term.cursor_style", quoteStr(cursorStyleName(cursorShape)));
    }
    if (cursorBlink != base.cursorBlink) {
        add("term.cursor_blink", boolStr(cursorBlink));
    }
    if (bell != base.bell) add("term.bell", quoteStr(bellName(bell)));

    if (paddingPx != base.paddingPx) add("misc.padding", intStr(paddingPx));

    if (showTabBar != base.showTabBar) {
        add("tabs.show", boolStr(showTabBar));
    }
    if (tabBarHeightPx != base.tabBarHeightPx) {
        add("tabs.height", intStr(tabBarHeightPx));
    }

    if (hotkey != base.hotkey) add("keys.hotkey", quoteStr(hotkey));
    if (keyScrollUp != base.keyScrollUp) {
        add("keys.scroll_up", quoteStr(keyScrollUp));
    }
    if (keyScrollDown != base.keyScrollDown) {
        add("keys.scroll_down", quoteStr(keyScrollDown));
    }
    if (keyPageUp != base.keyPageUp) {
        add("keys.page_up", quoteStr(keyPageUp));
    }
    if (keyPageDown != base.keyPageDown) {
        add("keys.page_down", quoteStr(keyPageDown));
    }
    if (keyScrollTop != base.keyScrollTop) {
        add("keys.scroll_top", quoteStr(keyScrollTop));
    }
    if (keyScrollBottom != base.keyScrollBottom) {
        add("keys.scroll_bottom", quoteStr(keyScrollBottom));
    }
    if (keyCopy != base.keyCopy) add("keys.copy", quoteStr(keyCopy));
    if (keyPaste != base.keyPaste) add("keys.paste", quoteStr(keyPaste));
    if (keySettings != base.keySettings) {
        add("keys.settings", quoteStr(keySettings));
    }
    if (keyNewTab != base.keyNewTab) {
        add("keys.new_tab", quoteStr(keyNewTab));
    }
    if (keyCloseTab != base.keyCloseTab) {
        add("keys.close_tab", quoteStr(keyCloseTab));
    }
    if (keyNextTab != base.keyNextTab) {
        add("keys.next_tab", quoteStr(keyNextTab));
    }
    if (keyPrevTab != base.keyPrevTab) {
        add("keys.prev_tab", quoteStr(keyPrevTab));
    }

    if (themeName != base.themeName) {
        add("theme.name", quoteStr(themeName));
    }
    if (themeFile != base.themeFile) {
        add("theme.file", quoteStr(themeFile));
    }
    // Switching base theme (name/file) must emit the four base colours even
    // when they happen to equal the snapshot: reload starts from the default
    // preset, and "Custom" (empty name) has nothing else to restore them from.
    const bool themeBaseChanged = themeName != base.themeName ||
                                  themeFile != base.themeFile;
    if (themeBaseChanged || theme.defaultBg != base.theme.defaultBg) {
        add("theme.background", colorStr(theme.defaultBg, theme));
    }
    if (themeBaseChanged || theme.defaultFg != base.theme.defaultFg) {
        add("theme.foreground", colorStr(theme.defaultFg, theme));
    }
    if (themeBaseChanged || theme.cursor != base.theme.cursor) {
        add("theme.cursor", colorStr(theme.cursor, theme));
    }
    if (themeBaseChanged || theme.selection != base.theme.selection) {
        add("theme.selection", colorStr(theme.selection, theme));
    }

    // A preset/file switch must also rewrite the first 16 palette colours:
    // otherwise an old explicit/imported palette keeps overriding the newly
    // selected preset after reload. A changed custom palette needs the same
    // treatment. Never emit all 256 entries; the index cube is derived.
    bool paletteChanged = themeBaseChanged;
    for (int i = 0; i < 16 && !paletteChanged; ++i) {
        paletteChanged = theme.palette[i] != base.theme.palette[i];
    }
    if (paletteChanged) {
        std::string palette = "[";
        for (int i = 0; i < 16; ++i) {
            if (i != 0) palette += ", ";
            palette += colorStr(theme.palette[i], theme);
        }
        palette += "]";
        add("theme.palette", std::move(palette));
    }

    return out;
}

}  // namespace pt
