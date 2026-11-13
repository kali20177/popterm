// Hotkey parsing and event matching (shared by the global hotkey and the
// configurable terminal keybindings).
#include <SDL3/SDL_keycode.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "core/Hotkey.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
                         __LINE__, #cond);                              \
            ++gFailures;                                                \
        }                                                               \
    } while (0)

HotkeySpec mustParse(const char* text) {
    HotkeySpec spec;
    std::string err;
    if (!parseHotkey(text, &spec, &err)) {
        std::fprintf(stderr, "parseHotkey(\"%s\") failed: %s\n", text,
                     err.c_str());
        ++gFailures;
    }
    return spec;
}

void testParsing() {
    const HotkeySpec scrollUp = mustParse("ctrl+shift+up");
    CHECK(scrollUp.key == SDLK_UP);
    CHECK((scrollUp.mods & kModCtrl) != 0);
    CHECK((scrollUp.mods & kModShift) != 0);
    CHECK((scrollUp.mods & kModAlt) == 0);

    const HotkeySpec copy = mustParse("super+c");
    CHECK(copy.key == SDLK_C);
    CHECK((copy.mods & kModSuper) != 0);

    const HotkeySpec altF1 = mustParse("alt+f1");
    CHECK(altF1.key == SDLK_F1);
    CHECK((altF1.mods & kModAlt) != 0);

    const HotkeySpec pageDown = mustParse("shift+pagedown");
    CHECK(pageDown.key == SDLK_PAGEDOWN);

    const HotkeySpec grave = mustParse("ctrl+alt+`");
    CHECK(grave.key == SDLK_GRAVE);

    // Tab bindings: "tab" is a key name, not a modifier.
    const HotkeySpec nextTab = mustParse("ctrl+tab");
    CHECK(nextTab.key == SDLK_TAB);
    CHECK((nextTab.mods & kModCtrl) != 0);
    CHECK((nextTab.mods & kModShift) == 0);

    const HotkeySpec prevTab = mustParse("ctrl+shift+tab");
    CHECK(prevTab.key == SDLK_TAB);
    CHECK((prevTab.mods & kModShift) != 0);

    HotkeySpec bad;
    std::string err;
    CHECK(!parseHotkey("ctrl+nosuchkey", &bad, &err));
    CHECK(!parseHotkey("hyper+x", &bad, &err));
    CHECK(!parseHotkey("", &bad, &err));
}

void testMatching() {
    const HotkeySpec scrollUp = mustParse("ctrl+shift+up");
    CHECK(hotkeyMatches(scrollUp, SDLK_UP,
                        SDL_KMOD_CTRL | SDL_KMOD_SHIFT));
    CHECK(hotkeyMatches(scrollUp, SDLK_UP,
                        SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT | SDL_KMOD_CAPS |
                            SDL_KMOD_NUM));
    CHECK(!hotkeyMatches(scrollUp, SDLK_UP, SDL_KMOD_CTRL));
    CHECK(!hotkeyMatches(scrollUp, SDLK_UP,
                         SDL_KMOD_CTRL | SDL_KMOD_SHIFT | SDL_KMOD_ALT));
    CHECK(!hotkeyMatches(scrollUp, SDLK_DOWN,
                         SDL_KMOD_CTRL | SDL_KMOD_SHIFT));

    const HotkeySpec copy = mustParse("super+c");
    CHECK(hotkeyMatches(copy, SDLK_C, SDL_KMOD_LGUI));
    CHECK(hotkeyMatches(copy, SDLK_C, SDL_KMOD_RGUI));
    CHECK(!hotkeyMatches(copy, SDLK_C, SDL_KMOD_CTRL));
    CHECK(!hotkeyMatches(copy, SDLK_C, SDL_KMOD_GUI | SDL_KMOD_SHIFT));

    const HotkeySpec disabled;
    CHECK(!hotkeyMatches(disabled, SDLK_C, 0));
    CHECK(!hotkeyMatches(disabled, SDLK_C, SDL_KMOD_GUI));
}

// Config bindings fall back to the default chord when the configured one does
// not parse. The fallback must actually be assigned to the output: parsing it
// and dropping the result silently disabled the binding.
void testBindingFallback() {
    HotkeySpec out;
    std::string err;

    CHECK(parseBindingOrFallback("ctrl+shift+up", "super+c", &out, &err));
    CHECK(out.key == SDLK_UP);
    CHECK((out.mods & kModCtrl) != 0);
    CHECK((out.mods & kModShift) != 0);
    CHECK(err.empty());

    CHECK(!parseBindingOrFallback("ctrl+nosuchkey", "super+c", &out, &err));
    CHECK(!err.empty());
    CHECK(out.key == SDLK_C);
    CHECK((out.mods & kModSuper) != 0);
    CHECK(out.text == "super+c");

    // An empty configured value disables the binding silently.
    CHECK(parseBindingOrFallback("", "super+c", &out, &err));
    CHECK(out.key == 0);
    CHECK(err.empty());

    // A broken fallback also disables rather than keeping a stale chord.
    out = mustParse("ctrl+shift+up");
    CHECK(!parseBindingOrFallback("ctrl+nosuchkey", "also+nosuchkey", &out,
                                  &err));
    CHECK(out.key == 0);
    CHECK(!err.empty());
}

// The settings panel records a chord instead of asking the user to type it;
// the recorded text must parse back to the same key and modifiers.
void testFormatting() {
    std::string text;

    CHECK(formatHotkeyBinding(SDLK_UP, SDL_KMOD_CTRL | SDL_KMOD_SHIFT, &text));
    CHECK(text == "ctrl+shift+up");
    const HotkeySpec scrollUp = mustParse(text.c_str());
    CHECK(scrollUp.key == SDLK_UP);
    CHECK((scrollUp.mods & kModCtrl) != 0);
    CHECK((scrollUp.mods & kModShift) != 0);

    CHECK(formatHotkeyBinding(SDLK_C, SDL_KMOD_LGUI, &text));
    CHECK(text == "super+c");
    const HotkeySpec copy = mustParse(text.c_str());
    CHECK(copy.key == SDLK_C);
    CHECK((copy.mods & kModSuper) != 0);

    CHECK(formatHotkeyBinding(SDLK_F1, SDL_KMOD_ALT, &text));
    CHECK(text == "alt+f1");
    CHECK(mustParse(text.c_str()).key == SDLK_F1);

    CHECK(formatHotkeyBinding(SDLK_1, SDL_KMOD_CTRL, &text));
    CHECK(text == "ctrl+1");
    CHECK(mustParse(text.c_str()).key == SDLK_1);

    CHECK(formatHotkeyBinding(SDLK_GRAVE, SDL_KMOD_CTRL | SDL_KMOD_ALT,
                              &text));
    CHECK(text == "ctrl+alt+grave");
    CHECK(mustParse(text.c_str()).key == SDLK_GRAVE);

    CHECK(formatHotkeyBinding(SDLK_MINUS, SDL_KMOD_CTRL, &text));
    CHECK(text == "ctrl+minus");
    CHECK(mustParse(text.c_str()).key == SDLK_MINUS);

    CHECK(formatHotkeyBinding(SDLK_LEFTBRACKET, SDL_KMOD_CTRL, &text));
    CHECK(text == "ctrl+leftbracket");
    CHECK(mustParse(text.c_str()).key == SDLK_LEFTBRACKET);

    // Canonical modifier order, independent of the SDL left/right bits.
    CHECK(formatHotkeyBinding(SDLK_X, SDL_KMOD_RSHIFT | SDL_KMOD_LCTRL |
                                           SDL_KMOD_LALT | SDL_KMOD_LGUI,
                              &text));
    CHECK(text == "super+ctrl+alt+shift+x");
    const HotkeySpec everything = mustParse(text.c_str());
    CHECK(everything.key == SDLK_X);
    CHECK((everything.mods & (kModSuper | kModCtrl | kModAlt | kModShift)) ==
          (kModSuper | kModCtrl | kModAlt | kModShift));

    // A key with no config token is rejected so the capture keeps waiting.
    CHECK(!formatHotkeyBinding(SDLK_KP_1, SDL_KMOD_CTRL, &text));
}

}  // namespace

int main() {
    testParsing();
    testMatching();
    testBindingFallback();
    testFormatting();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all hotkey tests passed\n");
    return EXIT_SUCCESS;
}
