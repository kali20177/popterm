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

// The config spelling of one non-modifier key. Only names parseHotkey()
// accepts are emitted; keypad and media keys have no token yet and make the
// capture keep waiting.
bool bindingKeyToken(uint32_t key, std::string* out) {
    struct Named {
        uint32_t key;
        const char* name;
    };
    static constexpr Named kNamed[] = {
        {SDLK_GRAVE, "grave"},         {SDLK_SPACE, "space"},
        {SDLK_ESCAPE, "escape"},       {SDLK_RETURN, "return"},
        {SDLK_TAB, "tab"},             {SDLK_BACKSPACE, "backspace"},
        {SDLK_MINUS, "minus"},         {SDLK_EQUALS, "equal"},
        {SDLK_PLUS, "plus"},           {SDLK_LEFTBRACKET, "leftbracket"},
        {SDLK_RIGHTBRACKET, "rightbracket"},
        {SDLK_BACKSLASH, "backslash"}, {SDLK_SEMICOLON, "semicolon"},
        {SDLK_APOSTROPHE, "apostrophe"},
        {SDLK_COMMA, "comma"},         {SDLK_PERIOD, "period"},
        {SDLK_SLASH, "slash"},         {SDLK_UP, "up"},
        {SDLK_DOWN, "down"},           {SDLK_LEFT, "left"},
        {SDLK_RIGHT, "right"},         {SDLK_HOME, "home"},
        {SDLK_END, "end"},             {SDLK_PAGEUP, "pageup"},
        {SDLK_PAGEDOWN, "pagedown"},   {SDLK_INSERT, "insert"},
        {SDLK_DELETE, "delete"},       {SDLK_PRINTSCREEN, "printscreen"},
    };
    for (const Named& named : kNamed) {
        if (key == named.key) {
            *out = named.name;
            return true;
        }
    }
    if (key >= SDLK_A && key <= SDLK_Z) {
        *out = std::string(1, static_cast<char>('a' + (key - SDLK_A)));
        return true;
    }
    if (key >= SDLK_0 && key <= SDLK_9) {
        *out = std::string(1, static_cast<char>('0' + (key - SDLK_0)));
        return true;
    }
    if (key >= SDLK_F1 && key <= SDLK_F12) {
        *out = "f" + std::to_string(key - SDLK_F1 + 1);
        return true;
    }
    // F13..F24 live after the navigation scancodes, not next to F1..F12.
    if (key >= SDLK_F13 && key <= SDLK_F24) {
        *out = "f" + std::to_string(13 + (key - SDLK_F13));
        return true;
    }
    return false;
}

}  // namespace

bool formatHotkeyBinding(uint32_t sdlKeycode, uint16_t sdlMods,
                         std::string* out) {
    if (!out) return false;
    std::string token;
    if (!bindingKeyToken(sdlKeycode, &token)) return false;

    const uint16_t mods = canonicalMods(sdlMods);
    std::string text;
    auto add = [&](const char* part) {
        if (!text.empty()) text += '+';
        text += part;
    };
    if (mods & SDL_KMOD_GUI) add("super");
    if (mods & SDL_KMOD_CTRL) add("ctrl");
    if (mods & SDL_KMOD_ALT) add("alt");
    if (mods & SDL_KMOD_SHIFT) add("shift");
    add(token.c_str());
    *out = text;
    return true;
}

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
