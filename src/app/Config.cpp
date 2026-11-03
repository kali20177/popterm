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
            appendEscape(s[i++], &result);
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

bool parseColorText(const std::string& text, Color* out) {
    if (text.size() != 7 || text[0] != '#') return false;
    int v[6];
    for (int i = 0; i < 6; ++i) {
        v[i] = hexDigit(text[static_cast<size_t>(i) + 1]);
        if (v[i] < 0) return false;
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
// in colour entries; everything else is #RRGGBB.
bool themeColorValue(const std::string& raw, const Theme& theme, Color* out,
                     std::string* error, const std::string& what) {
    std::string text;
    if (!parseQuoted(raw, &text)) {
        *error = "expected a quoted colour for " + what;
        return false;
    }
    if (text == "CellForeground") {
        *out = theme.defaultFg;
        return true;
    }
    if (text == "CellBackground") {
        *out = theme.defaultBg;
        return true;
    }
    Color color;
    if (!parseColorText(text, &color)) {
        *error = "expected \"#RRGGBB\" for " + what;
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

// [colors.*] blocks copied from Alacritty map straight onto the theme.
void applyColorsKey(Config& cfg, Section section, const std::string& key,
                    const std::string& raw, std::string* error) {
    const Theme& theme = cfg.theme;
    switch (section) {
        case Section::ColorsPrimary:
            if (key == "background") {
                themeColorValue(raw, theme, &cfg.theme.defaultBg, error,
                                "colors.primary.background");
            } else if (key == "foreground") {
                themeColorValue(raw, theme, &cfg.theme.defaultFg, error,
                                "colors.primary.foreground");
            }
            break;
        case Section::ColorsCursor:
            if (key == "cursor") {
                themeColorValue(raw, theme, &cfg.theme.cursor, error,
                                "colors.cursor.cursor");
            }
            break;
        case Section::ColorsSelection:
            if (key == "background") {
                themeColorValue(raw, theme, &cfg.theme.selection, error,
                                "colors.selection.background");
            }
            break;
        case Section::ColorsNormal:
        case Section::ColorsBright: {
            const bool bright = section == Section::ColorsBright;
            int index = 0;
            if (!ansiColorIndex(key, bright, &index)) break;
            const std::string what = std::string(bright ? "colors.bright."
                                                        : "colors.normal.") +
                                     key;
            themeColorValue(raw, theme, &cfg.theme.palette[index], error,
                            what);
            break;
        }
        default:
            break;
    }
}

void applyKey(Config& cfg, Section section, const std::string& key,
              const std::string& raw, std::string* error) {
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
                    if (sv == "auto" || sv == "zh" || sv == "en") {
                        cfg.language = sv;
                    } else {
                        *error = "expected auto|zh|en for app.language";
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
                        cfg.themeName.clear();
                    } else if (const int index = findThemePreset(sv);
                               index >= 0) {
                        cfg.themeName = themePresetSlug(index);
                    } else {
                        // A typo must not discard the whole file; the base
                        // theme applied by the pre-scan (or the default) stays.
                        logWarn("config: unknown theme '%s' (known: %s, ...)",
                                sv.c_str(), themePresetSlug(0));
                        cfg.themeName = sv;
                    }
                }
            } else if (key == "file") {
                if (stringValue(raw, &sv, error, "theme.file")) {
                    cfg.themeFile = sv;
                }
            } else if (key == "background") {
                if (parseColor(raw, &color)) {
                    cfg.theme.defaultBg = color;
                } else {
                    *error = "expected \"#RRGGBB\" for theme.background";
                }
            } else if (key == "foreground") {
                if (parseColor(raw, &color)) {
                    cfg.theme.defaultFg = color;
                } else {
                    *error = "expected \"#RRGGBB\" for theme.foreground";
                }
            } else if (key == "cursor") {
                if (parseColor(raw, &color)) {
                    cfg.theme.cursor = color;
                } else {
                    *error = "expected \"#RRGGBB\" for theme.cursor";
                }
            } else if (key == "selection") {
                if (parseColor(raw, &color)) {
                    cfg.theme.selection = color;
                } else {
                    *error = "expected \"#RRGGBB\" for theme.selection";
                }
            } else if (key == "palette") {
                std::vector<std::string> items;
                if (!parseStringArray(raw, &items)) {
                    *error = "expected an array of \"#RRGGBB\" strings for "
                             "theme.palette";
                    break;
                }
                const size_t count = std::min<size_t>(items.size(), 256);
                for (size_t i = 0; i < count; ++i) {
                    if (!parseColorText(items[i], &color)) {
                        *error = "invalid colour in theme.palette at index " +
                                 std::to_string(i);
                        break;
                    }
                    cfg.theme.palette[i] = color;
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

    // Theme base first: [theme] name/file are applied before the line-by-line
    // pass, so explicit colours and [colors.*] blocks override them no matter
    // where they appear in the file. This is what makes a pasted Alacritty
    // colour block win over the selected preset.
    {
        std::string nameSetting;
        std::string fileSetting;
        Section scanSection = Section::Unknown;
        std::istringstream scan(content);
        std::string line;
        while (std::getline(scan, line)) {
            line = trim(stripComment(line));
            if (line.empty()) continue;
            if (line.front() == '[') {
                const size_t close = line.find(']');
                if (close == std::string::npos) continue;
                scanSection = sectionFromName(
                    trim(line.substr(1, close - 1)));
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

        if (!nameSetting.empty()) {
            const int index = findThemePreset(nameSetting);
            if (index >= 0) {
                applyThemePreset(index, &cfg.theme);
                cfg.themeName = themePresetSlug(index);
            }
        }

        if (!fileSetting.empty()) {
            std::string resolved = fileSetting;
            if (resolved.rfind("~/", 0) == 0) {
                if (const char* home = std::getenv("HOME")) {
                    resolved = std::string(home) + resolved.substr(1);
                }
            } else if (!resolved.empty() && resolved.front() != '/' &&
                       !path.empty()) {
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
                if (scheme.name.empty()) {
                    logInfo("config: theme loaded from %s", resolved.c_str());
                } else {
                    logInfo("config: theme '%s' loaded from %s",
                            scheme.name.c_str(), resolved.c_str());
                }
            } else {
                logWarn("config: theme file %s: %s", resolved.c_str(),
                        themeErr.c_str());
            }
        }
    }

    std::istringstream in(content);
    std::string line;
    int lineNo = 0;
    Section section = Section::Unknown;

    auto defaults = [&]() {
        Config d;
        d.theme = makeDefaultTheme();
        d.path = path;
        return d;
    };

    auto report = [&](const std::string& msg) {
        if (err && err->empty()) {
            *err = "line " + std::to_string(lineNo) + ": " + msg;
        }
    };

    bool failed = false;
    while (std::getline(in, line)) {
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.pop_back();

        const std::string text = trim(stripComment(line));
        if (text.empty()) continue;

        if (text.front() == '[') {
            if (text.size() < 2 || text.back() != ']') {
                report("unterminated section header");
                failed = true;
                break;
            }
            section = sectionFromName(
                trim(std::string_view(text).substr(1, text.size() - 2)));
            continue;
        }

        const size_t eq = findEquals(text);
        if (eq == std::string::npos) {
            report("expected 'key = value'");
            failed = true;
            break;
        }

        const std::string key = trim(std::string_view(text).substr(0, eq));
        const std::string value = trim(std::string_view(text).substr(eq + 1));
        if (key.empty()) {
            report("empty key");
            failed = true;
            break;
        }
        if (value.empty()) {
            report("missing value for '" + key + "'");
            failed = true;
            break;
        }

        std::string keyError;
        applyKey(cfg, section, key, value, &keyError);
        if (!keyError.empty()) {
            report(keyError);
            failed = true;
            break;
        }
    }

    // A malformed file is not half-applied: the caller asked for defaults.
    if (failed) return defaults();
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

}  // namespace

bool Config::patchFile(
    const std::string& path,
    const std::vector<std::pair<std::string, std::string>>& updates,
    std::string* err) {
    if (path.empty()) {
        if (err) *err = "no config path";
        return false;
    }

    std::vector<std::string> lines;
    {
        std::ifstream file(path, std::ios::binary);
        std::string line;
        while (std::getline(file, line)) {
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
            // Preserve the original indentation, replace the whole statement
            // (an inline comment on that line is dropped).
            const size_t indent = lines[matching].find_first_not_of(" \t");
            const std::string prefix =
                indent == std::string::npos ? "" : lines[matching].substr(0, indent);
            lines[matching] = prefix + keyName + " = " + value;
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
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (err) *err = "cannot write " + tmp;
            return false;
        }
        for (const std::string& line : lines) out << line << '\n';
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
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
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

std::string colorStr(const Color& c) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "\"#%02x%02x%02x\"",
                  static_cast<unsigned>((c.rgbValue() >> 16) & 0xFFu),
                  static_cast<unsigned>((c.rgbValue() >> 8) & 0xFFu),
                  static_cast<unsigned>(c.rgbValue() & 0xFFu));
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
    if (theme.defaultBg != base.theme.defaultBg) {
        add("theme.background", colorStr(theme.defaultBg));
    }
    if (theme.defaultFg != base.theme.defaultFg) {
        add("theme.foreground", colorStr(theme.defaultFg));
    }
    if (theme.cursor != base.theme.cursor) {
        add("theme.cursor", colorStr(theme.cursor));
    }
    if (theme.selection != base.theme.selection) {
        add("theme.selection", colorStr(theme.selection));
    }

    return out;
}

}  // namespace pt
