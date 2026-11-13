#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace pt {

// Platform-neutral modifier bits. The platform layer translates these to its
// native representation (Carbon modifiers, X11 masks, ...).
enum HotkeyMod : uint16_t {
    kModSuper = 1u << 0,
    kModCtrl  = 1u << 1,
    kModAlt   = 1u << 2,
    kModShift = 1u << 3,
};

struct HotkeySpec {
    std::string text;      // original, e.g. "super+grave"
    uint32_t key = 0;      // SDL_Keycode
    uint16_t mods = 0;     // HotkeyMod bits
};

// Parses strings like "Super+Grave", "Ctrl+Shift+Space", "Alt+F1".
// Uses SDL key names plus a few friendly aliases. Returns false on parse error.
bool parseHotkey(std::string_view text, HotkeySpec* out, std::string* err);

// Parses a configurable binding with a default chord. An empty `text` disables
// the binding and returns true. When `text` is invalid, `*out` receives the
// parsed `fallback` (or a disabled spec when the fallback is invalid too) and
// `*err` receives the configured chord's error; the return is false so the
// caller can warn. A valid configured chord goes straight to `*out`.
bool parseBindingOrFallback(std::string_view text, std::string_view fallback,
                            HotkeySpec* out, std::string* err);

// Human-readable rendering for logs: "Super+`".
std::string hotkeyToString(const HotkeySpec& spec);

// Builds the config spelling for a captured SDL key event: "ctrl+shift+up".
// Modifiers are canonicalised (super+ctrl+alt+shift order) and the key uses
// the same names parseHotkey() accepts, so the result round-trips. Returns
// false for keys without a config token (keypad, media, ...); a capture widget
// should keep waiting for a usable key.
bool formatHotkeyBinding(uint32_t sdlKeycode, uint16_t sdlMods,
                         std::string* out);

// Matches an SDL key event against a parsed hotkey. sdlMods uses SDL_KMOD_*
// bits; lock keys are ignored. A spec with key == 0 (disabled) never matches.
bool hotkeyMatches(const HotkeySpec& spec, uint32_t sdlKeycode,
                   uint16_t sdlMods);

}  // namespace pt
