#include "core/ThemeIO.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace pt {
namespace {

std::string trim(std::string_view in) {
    size_t begin = 0;
    size_t end = in.size();
    while (begin < end &&
           std::isspace(static_cast<unsigned char>(in[begin]))) {
        ++begin;
    }
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(in[end - 1]))) {
        --end;
    }
    return std::string(in.substr(begin, end - begin));
}

std::string lower(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

std::string stripComment(std::string_view line) {
    bool inQuotes = false;
    std::string out;
    out.reserve(line.size());
    for (size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '"' && (i == 0 || line[i - 1] != '\\')) {
            inQuotes = !inQuotes;
        }
        if (ch == '#' && !inQuotes) break;
        out.push_back(ch);
    }
    return out;
}

int hexDigit(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

// "#RRGGBB" or "#RRGGBBAA" (alpha is ignored).
bool parseHexColor(std::string_view text, Color* out) {
    if (text.size() != 7 && text.size() != 9) return false;
    if (text.front() != '#') return false;
    uint8_t rgb[3] = {};
    for (int i = 0; i < 3; ++i) {
        const int hi = hexDigit(text[1 + i * 2]);
        const int lo = hexDigit(text[2 + i * 2]);
        if (hi < 0 || lo < 0) return false;
        rgb[i] = static_cast<uint8_t>(hi * 16 + lo);
    }
    *out = Color::rgb(rgb[0], rgb[1], rgb[2]);
    return true;
}

bool parseQuoted(std::string_view raw, std::string* out) {
    std::string text = trim(raw);
    if (text.size() < 2 || text.front() != '"') return false;
    size_t i = 1;
    std::string value;
    while (i < text.size()) {
        char ch = text[i++];
        if (ch == '"') {
            *out = std::move(value);
            return true;
        }
        if (ch == '\\' && i < text.size()) {
            const char escaped = text[i++];
            if (escaped == 'n') value.push_back('\n');
            else if (escaped == 't') value.push_back('\t');
            else value.push_back(escaped);
            continue;
        }
        value.push_back(ch);
    }
    return false;
}

bool readFile(const std::string& path, std::string* out, std::string* err) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (err) *err = "cannot open " + path;
        return false;
    }
    *out = std::string((std::istreambuf_iterator<char>(file)),
                       std::istreambuf_iterator<char>());
    if (out->empty()) {
        if (err) *err = "empty theme file: " + path;
        return false;
    }
    return true;
}

bool ansiIndex(const std::string& name, bool bright, int* index) {
    static const char* const kNames[8] = {"black", "red",     "green",
                                          "yellow", "blue",   "magenta",
                                          "cyan",  "white"};
    for (int i = 0; i < 8; ++i) {
        if (name == kNames[i]) {
            *index = (bright ? 8 : 0) + i;
            return true;
        }
    }
    return false;
}

// Maps a colour string from a theme file. CellForeground / CellBackground are
// Alacritty's "use the theme's default" sentinels.
bool themeColor(std::string_view raw, const Theme& theme, Color* out,
                std::string* err, std::string_view what) {
    std::string text = trim(raw);
    if (!text.empty() && text.front() == '"') {
        if (!parseQuoted(text, &text)) text.clear();
    }
    if (text == "CellForeground") {
        *out = theme.defaultFg;
        return true;
    }
    if (text == "CellBackground") {
        *out = theme.defaultBg;
        return true;
    }
    if (parseHexColor(text, out)) return true;
    if (err) *err = "invalid colour for " + std::string(what) + ": " + text;
    return false;
}

// ---------------------------------------------------------------------------
// Alacritty TOML: [colors.primary] / normal / bright / cursor / selection
// ---------------------------------------------------------------------------

bool applyAlacrittyEntry(Theme* theme, const std::string& section,
                         const std::string& key, const std::string& value,
                         std::string* err) {
    if (section == "colors.primary") {
        if (key == "background") {
            return themeColor(value, *theme, &theme->defaultBg, err,
                              "colors.primary.background");
        }
        if (key == "foreground") {
            return themeColor(value, *theme, &theme->defaultFg, err,
                              "colors.primary.foreground");
        }
        return true;  // dim_foreground etc. are not modelled
    }
    if (section == "colors.cursor") {
        if (key == "cursor") {
            return themeColor(value, *theme, &theme->cursor, err,
                              "colors.cursor.cursor");
        }
        return true;  // "text" has no separate slot
    }
    if (section == "colors.selection") {
        if (key == "background") {
            return themeColor(value, *theme, &theme->selection, err,
                              "colors.selection.background");
        }
        return true;
    }
    if (section == "colors.normal" || section == "colors.bright") {
        int index = 0;
        if (!ansiIndex(key, section == "colors.bright", &index)) return true;
        return themeColor(value, *theme, &theme->palette[index], err,
                          section + "." + key);
    }
    return true;  // colors.indexed_colors and friends
}

bool loadAlacritty(const std::string& text, Theme* theme, std::string* err) {
    std::string section;
    int lineNo = 0;
    size_t start = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = trim(stripComment(
            std::string_view(text).substr(start, end - start)));
        start = end + 1;
        ++lineNo;

        if (line.empty()) continue;
        if (line.front() == '[') {
            const size_t close = line.find(']');
            if (close == std::string::npos) {
                if (err) *err = "line " + std::to_string(lineNo) +
                                ": unterminated section";
                return false;
            }
            section = lower(trim(std::string_view(line).substr(
                1, close - 1)));
            continue;
        }
        if (section.rfind("colors.", 0) != 0) continue;

        const size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        const std::string key =
            lower(trim(std::string_view(line).substr(0, equals)));
        const std::string value = trim(line.substr(equals + 1));
        if (!applyAlacrittyEntry(theme, section, key, value, err)) {
            if (err && !err->empty()) {
                *err = "line " + std::to_string(lineNo) + ": " + *err;
            }
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Windows Terminal colour scheme (JSON)
// ---------------------------------------------------------------------------

bool jsonStringValue(const std::string& text, const std::string& key,
                     std::string* out) {
    const std::string needle = "\"" + key + "\"";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    pos = text.find(':', pos + needle.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < text.size() &&
           std::isspace(static_cast<unsigned char>(text[pos]))) {
        ++pos;
    }
    if (pos >= text.size() || text[pos] != '"') return false;
    ++pos;
    std::string value;
    while (pos < text.size()) {
        char ch = text[pos++];
        if (ch == '"') {
            *out = std::move(value);
            return true;
        }
        if (ch == '\\' && pos < text.size()) {
            value.push_back(text[pos++]);
        } else {
            value.push_back(ch);
        }
    }
    return false;
}

bool loadWindowsTerminal(const std::string& text, Theme* theme) {
    struct Entry {
        const char* key;
        Color* target;
    };
    std::vector<Entry> entries = {
        {"background", &theme->defaultBg},
        {"foreground", &theme->defaultFg},
        {"cursorColor", &theme->cursor},
        {"selectionBackground", &theme->selection},
        {"black", &theme->palette[0]},
        {"red", &theme->palette[1]},
        {"green", &theme->palette[2]},
        {"yellow", &theme->palette[3]},
        {"blue", &theme->palette[4]},
        {"purple", &theme->palette[5]},
        {"magenta", &theme->palette[5]},
        {"cyan", &theme->palette[6]},
        {"white", &theme->palette[7]},
        {"brightBlack", &theme->palette[8]},
        {"brightRed", &theme->palette[9]},
        {"brightGreen", &theme->palette[10]},
        {"brightYellow", &theme->palette[11]},
        {"brightBlue", &theme->palette[12]},
        {"brightPurple", &theme->palette[13]},
        {"brightMagenta", &theme->palette[13]},
        {"brightCyan", &theme->palette[14]},
        {"brightWhite", &theme->palette[15]},
    };
    for (const Entry& entry : entries) {
        std::string value;
        if (!jsonStringValue(text, entry.key, &value)) continue;
        if (value.empty() || value == "null") continue;
        Color color;
        if (parseHexColor(value, &color)) *entry.target = color;
    }
    return true;
}

// ---------------------------------------------------------------------------
// iTerm2 .itermcolors (XML plist)
// ---------------------------------------------------------------------------

bool plistComponent(const std::string& text, size_t begin, size_t end,
                    const char* component, double* out) {
    const std::string key = std::string("<key>") + component + "</key>";
    size_t pos = text.find(key, begin);
    if (pos == std::string::npos || pos >= end) return false;
    const size_t real = text.find("<real>", pos);
    const size_t integer = text.find("<integer>", pos);
    const bool useReal =
        real != std::string::npos && real < end &&
        (integer == std::string::npos || integer > real || integer >= end);
    const size_t tagPos = useReal ? real : integer;
    if (tagPos == std::string::npos || tagPos >= end) return false;
    const size_t valueStart = text.find('>', tagPos);
    if (valueStart == std::string::npos || valueStart >= end) return false;
    const size_t valueEnd = text.find('<', valueStart + 1);
    if (valueEnd == std::string::npos || valueEnd > end) return false;
    const std::string number =
        trim(std::string_view(text).substr(valueStart + 1,
                                          valueEnd - valueStart - 1));
    char* parseEnd = nullptr;
    const double value = std::strtod(number.c_str(), &parseEnd);
    if (parseEnd == number.c_str() || !std::isfinite(value)) return false;
    // iTerm stores <real> 0..1 and occasionally <integer> 0..65535.
    *out = useReal ? value : (value > 1.0 ? value / 65535.0 : value);
    return true;
}

bool plistColor(const std::string& text, const char* key, Color* out) {
    const std::string needle = std::string("<key>") + key + "</key>";
    const size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    const size_t dictEnd = text.find("</dict>", pos);
    if (dictEnd == std::string::npos) return false;
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    if (!plistComponent(text, pos, dictEnd, "Red Component", &r) ||
        !plistComponent(text, pos, dictEnd, "Green Component", &g) ||
        !plistComponent(text, pos, dictEnd, "Blue Component", &b)) {
        return false;
    }
    auto channel = [](double value) {
        value = std::clamp(value, 0.0, 1.0);
        return static_cast<uint8_t>(std::lround(value * 255.0));
    };
    *out = Color::rgb(channel(r), channel(g), channel(b));
    return true;
}

bool plistString(const std::string& text, const char* key, std::string* out) {
    const std::string needle = std::string("<key>") + key + "</key>";
    size_t pos = text.find(needle);
    if (pos == std::string::npos) return false;
    const size_t open = text.find("<string>", pos);
    if (open == std::string::npos) return false;
    const size_t valueStart = open + 8;
    const size_t close = text.find("</string>", valueStart);
    if (close == std::string::npos) return false;
    *out = text.substr(valueStart, close - valueStart);
    return true;
}

bool loadIterm(const std::string& text, Theme* theme, std::string* name) {
    std::string value;
    if (plistString(text, "Name", &value)) *name = value;
    struct Entry {
        const char* key;
        Color* target;
    };
    std::vector<Entry> entries = {
        {"Background Color", &theme->defaultBg},
        {"Foreground Color", &theme->defaultFg},
        {"Cursor Color", &theme->cursor},
        {"Selection Color", &theme->selection},
    };
    for (const Entry& entry : entries) {
        Color color;
        if (plistColor(text, entry.key, &color)) *entry.target = color;
    }
    for (int i = 0; i < 16; ++i) {
        const std::string key = "Ansi " + std::to_string(i) + " Color";
        Color color;
        if (plistColor(text, key.c_str(), &color)) {
            theme->palette[i] = color;
        }
    }
    return true;
}

}  // namespace

bool loadThemeFile(const std::string& path, ThemeScheme* out,
                   std::string* err) {
    if (!out) {
        if (err) *err = "null theme output";
        return false;
    }
    if (err) err->clear();

    std::string text;
    if (!readFile(path, &text, err)) return false;

    out->name.clear();
    out->theme = makeDefaultTheme();

    std::string ext;
    const size_t dot = path.find_last_of('.');
    if (dot != std::string::npos) ext = lower(path.substr(dot));

    size_t first = 0;
    while (first < text.size() &&
           std::isspace(static_cast<unsigned char>(text[first]))) {
        ++first;
    }
    const char firstChar = first < text.size() ? text[first] : '\0';

    if (ext == ".itermcolors" || ext == ".plist" || firstChar == '<') {
        return loadIterm(text, &out->theme, &out->name);
    }
    if (ext == ".json" || firstChar == '{') {
        // Windows Terminal exports the scheme name next to the colours.
        std::string name;
        if (jsonStringValue(text, "name", &name)) out->name = name;
        return loadWindowsTerminal(text, &out->theme);
    }
    return loadAlacritty(text, &out->theme, err);
}

}  // namespace pt
