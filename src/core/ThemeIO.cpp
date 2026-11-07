#include "core/ThemeIO.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/Toml.h"

namespace pt {
namespace {

// The scanner is shared with the config loader; these declarations keep the
// import code reading as before while there is only one implementation.
using toml::appendUtf8;
using toml::findEquals;
using toml::hexDigit;
using toml::parseQuoted;
using toml::stripComment;
using toml::trim;

std::string lower(std::string text) {
    for (char& ch : text) {
        ch = static_cast<char>(
            std::tolower(static_cast<unsigned char>(ch)));
    }
    return text;
}

// "#RRGGBB" or "#RRGGBBAA" (alpha is ignored).
bool parseHexColor(std::string_view text, Color* out) {
    std::uint32_t rgb = 0;
    if (!toml::parseHexColor(text, &rgb)) return false;
    *out = Color::rgb(static_cast<std::uint8_t>((rgb >> 16) & 0xFFu),
                      static_cast<std::uint8_t>((rgb >> 8) & 0xFFu),
                      static_cast<std::uint8_t>(rgb & 0xFFu));
    return true;
}

bool readFile(const std::string& path, std::string* out, std::string* err) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        if (err) *err = "cannot open " + path;
        return false;
    }
    *out = std::string((std::istreambuf_iterator<char>(file)),
                       std::istreambuf_iterator<char>());
    if (out->size() >= 3 && out->compare(0, 3, "\xEF\xBB\xBF") == 0) {
        out->erase(0, 3);  // UTF-8 BOM must not confuse content sniffing
    }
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
// Alacritty's "use the theme's default" sentinels: keep them as sentinels so
// their meaning does not depend on whether the default was parsed yet. The
// renderer resolves them against the final theme.
bool themeColor(std::string_view raw, Color* out, std::string* err,
                std::string_view what) {
    std::string text = trim(raw);
    if (!text.empty() && (text.front() == '"' || text.front() == '\'')) {
        if (!parseQuoted(text, &text)) text.clear();
    }
    if (text == "CellForeground") {
        *out = Color::defaultFg();
        return true;
    }
    if (text == "CellBackground") {
        *out = Color::defaultBg();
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
                         int* recognized, std::string* err) {
    Color* target = nullptr;
    std::string what;
    if (section == "colors.primary") {
        if (key == "background") {
            target = &theme->defaultBg;
            what = "colors.primary.background";
        } else if (key == "foreground") {
            target = &theme->defaultFg;
            what = "colors.primary.foreground";
        }
    } else if (section == "colors.cursor") {
        if (key == "cursor") {
            target = &theme->cursor;
            what = "colors.cursor.cursor";
        }
    } else if (section == "colors.selection") {
        if (key == "background") {
            target = &theme->selection;
            what = "colors.selection.background";
        }
    } else if (section == "colors.normal" || section == "colors.bright") {
        int index = 0;
        if (ansiIndex(key, section == "colors.bright", &index)) {
            target = &theme->palette[index];
            what = section + "." + key;
        }
    }
    if (!target) return true;  // dim_foreground, indexed colours, ...

    Color parsed;
    if (!themeColor(value, &parsed, err, what)) return false;
    *target = parsed;
    ++*recognized;
    return true;
}

bool loadAlacritty(const std::string& text, Theme* theme, int* recognized,
                   std::string* err) {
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
            std::string name;
            bool unterminated = false;
            if (!toml::parseSectionHeader(line, &name, &unterminated)) {
                if (unterminated) {
                    if (err) {
                        *err = "line " + std::to_string(lineNo) +
                               ": unterminated section";
                    }
                    return false;
                }
                continue;
            }
            section = lower(name);
            continue;
        }
        if (section.rfind("colors.", 0) != 0) continue;

        const size_t equals = findEquals(line);
        if (equals == std::string::npos) continue;
        const std::string key =
            lower(trim(std::string_view(line).substr(0, equals)));
        const std::string value = trim(line.substr(equals + 1));
        if (!applyAlacrittyEntry(theme, section, key, value, recognized, err)) {
            if (err && !err->empty()) {
                *err = "line " + std::to_string(lineNo) + ": " + *err;
            }
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Windows Terminal colour scheme (JSON / JSONC)
// ---------------------------------------------------------------------------

struct WtScheme {
    std::string name;
    std::map<std::string, std::string> values;
};

size_t skipJsonWs(const std::string& text, size_t pos) {
    while (pos < text.size()) {
        const unsigned char ch = static_cast<unsigned char>(text[pos]);
        if (std::isspace(ch)) {
            ++pos;
            continue;
        }
        if (ch == '/' && pos + 1 < text.size() && text[pos + 1] == '/') {
            pos += 2;
            while (pos < text.size() && text[pos] != '\n') ++pos;
            continue;
        }
        if (ch == '/' && pos + 1 < text.size() && text[pos + 1] == '*') {
            pos += 2;
            while (pos + 1 < text.size() &&
                   !(text[pos] == '*' && text[pos + 1] == '/')) {
                ++pos;
            }
            pos = std::min(pos + 2, text.size());
            continue;
        }
        break;
    }
    return pos;
}

size_t skipJsonString(const std::string& text, size_t pos,
                      std::string* out) {
    if (pos >= text.size() || text[pos] != '"') return std::string::npos;
    ++pos;
    std::string value;
    while (pos < text.size()) {
        const char ch = text[pos++];
        if (ch == '"') {
            if (out) *out = std::move(value);
            return pos;
        }
        if (ch == '\\' && pos < text.size()) {
            const char escaped = text[pos++];
            switch (escaped) {
                case 'n': value.push_back('\n'); break;
                case 't': value.push_back('\t'); break;
                case 'r': value.push_back('\r'); break;
                case 'b': value.push_back('\b'); break;
                case 'f': value.push_back('\f'); break;
                case 'u': {
                    if (pos + 4 > text.size()) return std::string::npos;
                    uint32_t codepoint = 0;
                    for (int d = 0; d < 4; ++d) {
                        const int digit =
                            hexDigit(text[pos + static_cast<size_t>(d)]);
                        if (digit < 0) return std::string::npos;
                        codepoint = (codepoint << 4) |
                                    static_cast<uint32_t>(digit);
                    }
                    pos += 4;
                    appendUtf8(codepoint, &value);
                    break;
                }
                default: value.push_back(escaped); break;
            }
        } else {
            value.push_back(ch);
        }
    }
    return std::string::npos;
}

// Skips a balanced object/array starting at text[pos] and returns the index
// just past the closing bracket.
size_t skipJsonStructured(const std::string& text, size_t pos) {
    int depth = 0;
    while (pos < text.size()) {
        pos = skipJsonWs(text, pos);
        if (pos >= text.size()) return pos;
        const char ch = text[pos];
        if (ch == '"') {
            pos = skipJsonString(text, pos, nullptr);
            if (pos == std::string::npos) return text.size();
            continue;
        }
        if (ch == '{' || ch == '[') {
            ++depth;
            ++pos;
            continue;
        }
        if (ch == '}' || ch == ']') {
            --depth;
            ++pos;
            if (depth == 0) return pos;
            continue;
        }
        ++pos;
    }
    return pos;
}

// Skips one JSON value and returns the index after it.
size_t skipJsonValue(const std::string& text, size_t pos) {
    pos = skipJsonWs(text, pos);
    if (pos >= text.size()) return pos;
    const char ch = text[pos];
    if (ch == '"') {
        const size_t next = skipJsonString(text, pos, nullptr);
        return next == std::string::npos ? text.size() : next;
    }
    if (ch == '{' || ch == '[') return skipJsonStructured(text, pos);
    while (pos < text.size()) {
        const char c = text[pos];
        if (std::isspace(static_cast<unsigned char>(c)) || c == ',' ||
            c == '}' || c == ']') {
            break;
        }
        ++pos;
    }
    return pos;
}

// Reads the top-level string-valued keys of an object. Nested values are
// skipped, so a scheme object never inherits keys from a nested profile.
bool parseJsonObjectValues(const std::string& text, size_t pos,
                           std::map<std::string, std::string>* out) {
    pos = skipJsonWs(text, pos);
    if (pos >= text.size() || text[pos] != '{') return false;
    ++pos;
    while (true) {
        pos = skipJsonWs(text, pos);
        if (pos >= text.size()) return false;
        if (text[pos] == '}') return true;
        std::string key;
        pos = skipJsonString(text, pos, &key);
        if (pos == std::string::npos) return false;
        pos = skipJsonWs(text, pos);
        if (pos >= text.size() || text[pos] != ':') return false;
        ++pos;
        pos = skipJsonWs(text, pos);
        if (pos >= text.size()) return false;
        if (text[pos] == '"') {
            std::string value;
            pos = skipJsonString(text, pos, &value);
            if (pos == std::string::npos) return false;
            (*out)[key] = std::move(value);
        } else {
            pos = skipJsonValue(text, pos);
        }
        pos = skipJsonWs(text, pos);
        if (pos < text.size() && text[pos] == ',') {
            ++pos;
            continue;
        }
        if (pos < text.size() && text[pos] == '}') return true;
        return false;
    }
}

// Finds a top-level key and returns the index of its value.
bool findTopLevelKey(const std::string& text, const std::string& wanted,
                     size_t* valuePos) {
    size_t pos = skipJsonWs(text, 0);
    if (pos >= text.size() || text[pos] != '{') return false;
    ++pos;
    while (true) {
        pos = skipJsonWs(text, pos);
        if (pos >= text.size()) return false;
        if (text[pos] == '}') return false;
        std::string key;
        pos = skipJsonString(text, pos, &key);
        if (pos == std::string::npos) return false;
        pos = skipJsonWs(text, pos);
        if (pos >= text.size() || text[pos] != ':') return false;
        ++pos;
        pos = skipJsonWs(text, pos);
        if (key == wanted) {
            *valuePos = pos;
            return true;
        }
        pos = skipJsonValue(text, pos);
        pos = skipJsonWs(text, pos);
        if (pos < text.size() && text[pos] == ',') {
            ++pos;
            continue;
        }
        return false;
    }
}

bool parseSchemesArray(const std::string& text, size_t pos,
                       std::vector<WtScheme>* out) {
    pos = skipJsonWs(text, pos);
    if (pos >= text.size() || text[pos] != '[') return false;
    ++pos;
    while (true) {
        pos = skipJsonWs(text, pos);
        if (pos >= text.size()) return false;
        if (text[pos] == ']') return true;
        if (text[pos] != '{') return false;
        const size_t begin = pos;
        pos = skipJsonStructured(text, pos);
        if (pos > text.size()) return false;
        WtScheme scheme;
        const std::string object = text.substr(begin, pos - begin);
        if (!parseJsonObjectValues(object, 0, &scheme.values)) return false;
        const auto name = scheme.values.find("name");
        if (name != scheme.values.end()) scheme.name = name->second;
        out->push_back(std::move(scheme));
        pos = skipJsonWs(text, pos);
        if (pos < text.size() && text[pos] == ',') {
            ++pos;
            continue;
        }
        if (pos < text.size() && text[pos] == ']') return true;
        return false;
    }
}

int applyWindowsScheme(const WtScheme& scheme, Theme* theme) {
    struct Entry {
        const char* key;
        Color* target;
    };
    const Entry entries[] = {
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
    int recognized = 0;
    for (const Entry& entry : entries) {
        const auto found = scheme.values.find(entry.key);
        if (found == scheme.values.end()) continue;
        if (found->second.empty() || found->second == "null") continue;
        Color color;
        if (parseHexColor(found->second, &color)) {
            *entry.target = color;
            ++recognized;
        }
    }
    return recognized;
}

bool sameSchemeName(const std::string& a, const std::string& b) {
    return lower(trim(a)) == lower(trim(b));
}

std::string schemeNames(const std::vector<WtScheme>& schemes) {
    std::string out;
    for (const WtScheme& scheme : schemes) {
        if (scheme.name.empty()) continue;
        if (!out.empty()) out += ", ";
        out += scheme.name;
    }
    if (out.empty()) out = "(unnamed)";
    return out;
}

// Returns the number of recognised colours; zero means the file carried no
// usable scheme data.
int loadWindowsTerminal(const std::string& text, const std::string& selector,
                        Theme* theme, std::string* name, std::string* err) {
    const size_t start = skipJsonWs(text, 0);
    if (start >= text.size() || text[start] != '{') {
        if (err) {
            *err = "not a Windows Terminal JSON colour scheme";
        }
        return 0;
    }

    size_t schemesPos = 0;
    if (!findTopLevelKey(text, "schemes", &schemesPos)) {
        // A single standalone scheme object.
        std::map<std::string, std::string> values;
        if (!parseJsonObjectValues(text, skipJsonWs(text, 0), &values)) {
            if (err) *err = "malformed Windows Terminal JSON scheme";
            return 0;
        }
        const auto found = values.find("name");
        if (found != values.end()) *name = found->second;
        WtScheme scheme;
        scheme.values = std::move(values);
        return applyWindowsScheme(scheme, theme);
    }

    std::vector<WtScheme> schemes;
    if (!parseSchemesArray(text, schemesPos, &schemes)) {
        if (err) *err = "malformed \"schemes\" array";
        return 0;
    }
    if (schemes.empty()) {
        if (err) *err = "the file contains no colour schemes";
        return 0;
    }

    const WtScheme* chosen = nullptr;
    if (!selector.empty()) {
        for (const WtScheme& scheme : schemes) {
            if (scheme.name == selector ||
                sameSchemeName(scheme.name, selector)) {
                chosen = &scheme;
                break;
            }
        }
        if (!chosen) {
            if (err) {
                *err = "scheme '" + selector + "' not found (available: " +
                       schemeNames(schemes) + ")";
            }
            return 0;
        }
    } else if (schemes.size() == 1) {
        chosen = &schemes.front();
    } else {
        if (err) {
            *err = "the file contains " + std::to_string(schemes.size()) +
                   " schemes; select one with --scheme <name> (available: " +
                   schemeNames(schemes) + ")";
        }
        return 0;
    }

    *name = chosen->name;
    return applyWindowsScheme(*chosen, theme);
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
    // The tag decides the scale: <real> is already 0..1, while every
    // <integer> is a 0..65535 component (so <integer>1</integer> is 1/65535,
    // not 1.0).
    *out = useReal ? value : value / 65535.0;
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

int loadIterm(const std::string& text, Theme* theme, std::string* name) {
    std::string value;
    if (plistString(text, "Name", &value)) *name = value;

    int recognized = 0;
    struct Entry {
        const char* key;
        Color* target;
    };
    const Entry entries[] = {
        {"Background Color", &theme->defaultBg},
        {"Foreground Color", &theme->defaultFg},
        {"Cursor Color", &theme->cursor},
        {"Selection Color", &theme->selection},
    };
    for (const Entry& entry : entries) {
        Color color;
        if (plistColor(text, entry.key, &color)) {
            *entry.target = color;
            ++recognized;
        }
    }
    for (int i = 0; i < 16; ++i) {
        const std::string key = "Ansi " + std::to_string(i) + " Color";
        Color color;
        if (plistColor(text, key.c_str(), &color)) {
            theme->palette[i] = color;
            ++recognized;
        }
    }
    return recognized;
}

std::string fileExtension(const std::string& path) {
    // Only the basename contributes: dots in directory names must not be read
    // as an extension.
    const std::string filename = std::filesystem::path(path).filename().string();
    const size_t dot = filename.find_last_of('.');
    if (dot == std::string::npos) return {};
    return lower(filename.substr(dot));
}

Result<ThemeScheme> loadThemeFileImpl(const std::string& path,
                                      const std::string& schemeName) {
    std::string text;
    std::string error;
    if (!readFile(path, &text, &error)) return fail(std::move(error));

    ThemeScheme out;
    out.theme = makeDefaultTheme();

    const std::string ext = fileExtension(path);

    size_t first = 0;
    while (first < text.size() &&
           std::isspace(static_cast<unsigned char>(text[first]))) {
        ++first;
    }
    const char firstChar = first < text.size() ? text[first] : '\0';

    int recognized = 0;
    bool ok = false;
    if (ext == ".itermcolors" || ext == ".plist" || firstChar == '<') {
        recognized = loadIterm(text, &out.theme, &out.name);
        ok = true;
    } else if (ext == ".json" || firstChar == '{') {
        recognized =
            loadWindowsTerminal(text, schemeName, &out.theme, &out.name,
                                &error);
        ok = true;
    } else {
        ok = loadAlacritty(text, &out.theme, &recognized, &error);
    }

    if (!ok) {
        if (error.empty()) error = "cannot load theme file: " + path;
        return fail(std::move(error));
    }
    if (recognized == 0) {
        if (error.empty()) {
            error = "no recognised colours in theme file: " + path;
        }
        return fail(std::move(error));
    }
    return out;
}

}  // namespace

Result<ThemeScheme> loadThemeFile(const std::string& path) {
    return loadThemeFileImpl(path, std::string());
}

Result<ThemeScheme> loadThemeFile(const std::string& path,
                                  const std::string& schemeName) {
    return loadThemeFileImpl(path, schemeName);
}

}  // namespace pt
