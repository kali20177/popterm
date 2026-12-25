// Visual language for the settings panel: the theme-derived palette, the UI
// font set, vector icons and the small custom controls the panel draws on top
// of Dear ImGui. Kept separate from SettingsWindow so the config binding stays
// readable and every control has one implementation.
#pragma once

#include <string>
#include <vector>

#include <imgui.h>

#include "core/Types.h"

namespace pt {

struct UiFontSpec;
class FontMappings;

// One system UI face used at three sizes (ImGui's dynamic font atlas bakes a
// requested size from the same data) plus a monospace face for values and
// keycaps. The sizes are stored because PushFont() keeps the current size
// unless a size is passed explicitly.
struct UiFonts {
    ImFont* body = nullptr;
    ImFont* small = nullptr;
    ImFont* title = nullptr;
    ImFont* mono = nullptr;
    float bodySize = 15.0f;
    float smallSize = 12.0f;
    float titleSize = 20.0f;
    float monoSize = 12.0f;
};

// Every colour the panel uses, derived from the active terminal theme. The
// values are blended rather than hard-coded so light themes work too.
struct UiPalette {
    ImVec4 windowBg;
    ImVec4 sidebarBg;
    ImVec4 cardBg;
    ImVec4 cardBorder;
    ImVec4 fieldBg;
    ImVec4 fieldHover;
    ImVec4 fieldBorder;
    ImVec4 popupBg;
    ImVec4 popupBorder;
    ImVec4 separator;
    ImVec4 text;
    ImVec4 textDim;
    ImVec4 textFaint;
    ImVec4 accent;
    ImVec4 accentText;  // readable text/knob colour on an accent fill
    ImVec4 accentSoft;
    ImVec4 rowHover;
    ImVec4 danger;
    ImVec4 warning;
};

struct UiStyle {
    UiFonts fonts;
    UiPalette palette;
};

// Small helpers. Kept here so the panel and the controls agree on one blend.
ImVec4 uiToVec(uint32_t rgb);
ImVec4 uiMix(const ImVec4& a, const ImVec4& b, float t);
ImVec4 uiWithAlpha(ImVec4 color, float alpha);
ImU32 uiU32(const ImVec4& color);
float uiLuminance(const ImVec4& color);
std::string uiEllipsize(const char* text, float maxWidth);
// Exponential approach used for the toggle knob and the sidebar pill. The
// state lives in the current window's storage, keyed by id.
float uiTween(ImGuiID id, float target, float speed);

UiPalette uiPaletteFromTheme(const Theme& theme);
void uiApplyStyle(const UiPalette& palette);

// Loads the UI faces into the current ImGui context for the configured UI
// font. Sizes derive from UiFontSpec::px so the default 17 reproduces the
// historical 17/14/23/13 point set. Font files are read through read-only
// mappings held by `mappings`, which must outlive the ImGui context. Returns
// false when no UI face was found and the built-in font was used instead.
bool uiLoadFonts(UiFonts* fonts, const UiFontSpec& spec,
                 FontMappings* mappings);

enum class UiIcon {
    Appearance,
    Window,
    Terminal,
    Behavior,
    Keyboard,
    Search,
    Close,
    ChevronDown,
    Check,
    Warning,
    Update,
};

void uiDrawIcon(ImDrawList* draw, UiIcon icon, ImVec2 center, float size,
                ImU32 color, float thickness = 1.5f);

// !!!  Layout primitives  !!!

// A small muted section title with an accent dot. Resets the cursor x to the
// point where it started, so the card below keeps the full width.
void uiSectionLabel(const UiStyle& style, const char* text);

// Padding plus border a card puts around its rows, both sides together per
// axis. The panel sizes a card before drawing it, so the frame is read from
// the same values uiCardBegin() pushes.
ImVec2 uiCardFrame();

// Rounded card of the height the caller measured. Pushes its own style
// values; uiCardEnd() must be paired with it even when BeginChild() returns
// false.
void uiCardBegin(const UiStyle& style, const char* id, float height);
void uiCardEnd();

// Full-row hover/focus backdrop for rows whose whole surface is clickable.
void uiRowBackdrop(ImDrawList* draw, ImVec2 min, ImVec2 max,
                   const UiStyle& style, bool hovered, bool focused);

// Toggle switch, drawn from `t` (0 = off, 1 = on). The caller owns the input.
void uiToggleSwitch(ImDrawList* draw, ImGuiID animId, ImVec2 pos, bool value,
                    const UiStyle& style, bool hovered);

// Sliders keep ImGui's SliderInt/SliderFloat interaction (click, drag,
// keyboard, Ctrl+click input) and draw their own track, knob and value.
// Returns true on the frame an edit commits (mouse release / text commit).
bool uiSliderInt(const char* id, int* value, int lo, int hi, float width,
                 const UiStyle& style, bool percent = false);
bool uiSliderFloat(const char* id, float* value, float lo, float hi,
                   float width, const UiStyle& style, bool percent = false);

// Select field with a custom preview and chevron. Draw the popup items between
// uiBeginSelect() and uiEndSelect(); the pair always nests.
bool uiBeginSelect(const char* id, const char* preview, float width,
                   const UiStyle& style);
// Must be called with the value uiBeginSelect() returned: EndCombo() is only
// valid while the popup is open.
void uiEndSelect(bool open);

bool uiPrimaryButton(const char* label, const UiStyle& style, float width,
                     float height);
// Circular ghost icon button at an absolute position. Returns true when
// clicked.
bool uiIconButton(const char* id, UiIcon icon, ImVec2 pos, float box,
                  const UiStyle& style, bool dangerOnHover = false);

// Hotkey chord -> display keycaps. `valid` reports whether the chord parsed;
// an invalid chord becomes a single literal token.
std::vector<std::string> uiHotkeyTokens(const std::string& value, bool* valid);
float uiKeycapsWidth(const std::vector<std::string>& tokens,
                     const UiFonts& fonts);
// Draws the chips at `pos` (top-left) and returns the used width.
float uiDrawKeycaps(ImDrawList* draw, ImVec2 pos,
                    const std::vector<std::string>& tokens,
                    const UiStyle& style, bool hovered);
// Width of one chip, used for the Esc hint in the footer.
float uiKeycapWidth(const char* text, const UiFonts& fonts);

// Wrapped tooltip with a readable maximum width; the default one-line
// ImGui::SetTooltip spills long schema descriptions off screen.
void uiTooltip(const char* text);

}  // namespace pt
