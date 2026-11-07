#include "core/Hotkey.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <vector>

namespace pt {
namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t");
    size_t b = s.find_last_not_of(" \t");
    if (a == std::string::npos) return {};
    return s.substr(a, b - a + 1);
}

struct Alias {
    const char* name;
    SDL_Keycode key;
};

constexpr Alias kAliases[] = {
    {"grave", SDLK_GRAVE},       {"backtick", SDLK_GRAVE},
    {"`", SDLK_GRAVE},           {"space", SDLK_SPACE},
    {"escape", SDLK_ESCAPE},     {"esc", SDLK_ESCAPE},
    {"return", SDLK_RETURN},     {"enter", SDLK_RETURN},
    {"tab", SDLK_TAB},           {"backspace", SDLK_BACKSPACE},
    {"minus", SDLK_MINUS},       {"equal", SDLK_EQUALS},
    {"plus", SDLK_PLUS},         {"leftbracket", SDLK_LEFTBRACKET},
    {"rightbracket", SDLK_RIGHTBRACKET},
    {"backslash", SDLK_BACKSLASH}, {"semicolon", SDLK_SEMICOLON},
    {"apostrophe", SDLK_APOSTROPHE}, {"quote", SDLK_APOSTROPHE},
    {"comma", SDLK_COMMA},       {"period", SDLK_PERIOD},
    {"dot", SDLK_PERIOD},        {"slash", SDLK_SLASH},
    {"up", SDLK_UP},             {"down", SDLK_DOWN},
    {"left", SDLK_LEFT},         {"right", SDLK_RIGHT},
    {"home", SDLK_HOME},         {"end", SDLK_END},
    {"pageup", SDLK_PAGEUP},     {"pagedown", SDLK_PAGEDOWN},
    {"insert", SDLK_INSERT},     {"delete", SDLK_DELETE},
    {"printscreen", SDLK_PRINTSCREEN},
};

SDL_Keycode keyFromName(const std::string& raw) {
    const std::string name = lower(raw);
    for (const auto& a : kAliases) {
        if (name == a.name) return a.key;
    }
    if (name.size() == 1) {
        return SDL_GetKeyFromName(name.c_str());
    }
    SDL_Keycode k = SDL_GetKeyFromName(raw.c_str());
    if (k == SDLK_UNKNOWN) k = SDL_GetKeyFromName(name.c_str());
    return k;
}

}  // namespace

bool parseHotkey(std::string_view text, HotkeySpec* out, std::string* err) {
    if (!out) return false;
    HotkeySpec spec;
    spec.text = std::string(text);

    std::string current;
    std::vector<std::string> parts;
    for (char c : spec.text) {
        if (c == '+') {
            if (!current.empty()) parts.push_back(trim(current));
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) parts.push_back(trim(current));

    if (parts.empty()) {
        if (err) *err = "empty hotkey";
        return false;
    }

    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        const std::string m = lower(parts[i]);
        if (m == "super" || m == "cmd" || m == "command" || m == "meta" ||
            m == "win" || m == "logo") {
            spec.mods |= kModSuper;
        } else if (m == "ctrl" || m == "control") {
            spec.mods |= kModCtrl;
        } else if (m == "alt" || m == "option" || m == "opt") {
            spec.mods |= kModAlt;
        } else if (m == "shift") {
            spec.mods |= kModShift;
        } else {
            if (err) *err = "unknown modifier: " + parts[i];
            return false;
        }
    }

    spec.key = keyFromName(parts.back());
    if (spec.key == SDLK_UNKNOWN) {
        if (err) *err = "unknown key: " + parts.back();
        return false;
    }
    *out = spec;
    return true;
}

bool parseBindingOrFallback(std::string_view text, std::string_view fallback,
                            HotkeySpec* out, std::string* err) {
    if (!out) return false;
    if (text.empty()) {
        *out = HotkeySpec{};  // explicitly disabled
        if (err) err->clear();
        return true;
    }
    std::string configuredError;
    if (parseHotkey(text, out, &configuredError)) {
        if (err) err->clear();
        return true;
    }
    if (err) *err = configuredError;
    // The configured chord is unusable; use the default rather than leaving a
    // stale spec (or a disabled binding) in *out. A broken fallback disables.
    HotkeySpec spec;
    std::string fallbackError;
    if (parseHotkey(fallback, &spec, &fallbackError)) {
        *out = spec;
    } else {
        *out = HotkeySpec{};
    }
    return false;
}

std::string hotkeyToString(const HotkeySpec& spec) {
    std::string s;
    auto add = [&](const char* m) {
        if (!s.empty()) s += "+";
        s += m;
    };
    if (spec.mods & kModSuper) add("Super");
    if (spec.mods & kModCtrl) add("Ctrl");
    if (spec.mods & kModAlt) add("Alt");
    if (spec.mods & kModShift) add("Shift");
    if (!s.empty()) s += "+";
    s += SDL_GetKeyName(spec.key);
    return s;
}

namespace {

// Collapses the left/right modifier bits to a canonical set so a spec built
// with SDL_KMOD_GUI compares equal to an event carrying SDL_KMOD_LGUI.
uint16_t canonicalMods(uint16_t mods) {
    uint16_t out = 0;
    if (mods & SDL_KMOD_SHIFT) out |= SDL_KMOD_SHIFT;
    if (mods & SDL_KMOD_CTRL) out |= SDL_KMOD_CTRL;
    if (mods & SDL_KMOD_ALT) out |= SDL_KMOD_ALT;
    if (mods & SDL_KMOD_GUI) out |= SDL_KMOD_GUI;
    return out;
}

}  // namespace

bool hotkeyMatches(const HotkeySpec& spec, uint32_t sdlKeycode,
                   uint16_t sdlMods) {
    if (spec.key == 0 || spec.key != sdlKeycode) return false;

    uint16_t want = 0;
    if (spec.mods & kModSuper) want |= SDL_KMOD_GUI;
    if (spec.mods & kModCtrl) want |= SDL_KMOD_CTRL;
    if (spec.mods & kModAlt) want |= SDL_KMOD_ALT;
    if (spec.mods & kModShift) want |= SDL_KMOD_SHIFT;
    return canonicalMods(sdlMods) == want;
}

}  // namespace pt
