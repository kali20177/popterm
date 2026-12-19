#include "ui/SettingsUi.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "core/Hotkey.h"
#include "core/Log.h"
#include "render/FontSpec.h"
#include "ui/FontMappings.h"
#include "ui/SettingsGlyphs.h"

namespace pt {
namespace {

constexpr ImVec4 kTransparent(0.0f, 0.0f, 0.0f, 0.0f);

ImVec2 v2(float x, float y) { return ImVec2(x, y); }

// One physical face. TTC collections need a face index; single-file fonts
// ignore it.
struct FaceSpec {
    std::string path;
    int face = 0;
};

std::vector<FaceSpec> uiFaceCandidates() {
#if defined(__APPLE__)
    return {
        {"/System/Library/Fonts/SFNS.ttf", 0},
        {"/System/Library/Fonts/HelveticaNeue.ttc", 0},
        {"/System/Library/Fonts/Helvetica.ttc", 0},
        {"/System/Library/Fonts/Supplemental/Arial.ttf", 0},
    };
#else
    return {
        {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 0},
        {"/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", 0},
        {"/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
         0},
        {"/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf", 0},
    };
#endif
}

std::vector<FaceSpec> monoFaceCandidates() {
#if defined(__APPLE__)
    return {
        {"/System/Library/Fonts/SFNSMono.ttf", 0},
        {"/System/Library/Fonts/Menlo.ttc", 0},
    };
#else
    return {
        {"/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf", 0},
        {"/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
         0},
        {"/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf", 0},
    };
#endif
}

std::vector<FaceSpec> cjkFaceCandidates() {
#if defined(__APPLE__)
    return {
        {"/System/Library/Fonts/Hiragino Sans GB.ttc", 0},
        {"/System/Library/Fonts/Supplemental/Arial Unicode.ttf", 0},
        {"/Library/Fonts/Arial Unicode.ttf", 0},
    };
#else
    return {
        {"/usr/share/fonts/opentype/noto/NotoSansCJKsc-Regular.otf", 0},
        {"/usr/share/fonts/noto-cjk/NotoSansCJKsc-Regular.otf", 0},
        {"/usr/share/fonts/google-noto-cjk/NotoSansCJKsc-Regular.otf", 0},
        {"/usr/local/share/fonts/NotoSansCJKsc-Regular.otf", 0},
        {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", 0},
        {"/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc", 0},
        {"/usr/share/fonts/truetype/wqy/wqy-microhei.ttc", 0},
        {"/usr/share/fonts/truetype/arphic/uming.ttc", 0},
    };
#endif
}

const FaceSpec* firstExisting(const std::vector<FaceSpec>& candidates) {
    for (const FaceSpec& face : candidates) {
        if (std::filesystem::exists(face.path)) return &face;
    }
    return nullptr;
}

ImFont* addFace(const FaceSpec& face, float px, bool merge,
                const ImWchar* ranges, FontMappings* mappings) {
    if (!mappings) return nullptr;
    auto mapped = mappings->map(face.path);
    if (!mapped) return nullptr;
    const MappedFile& file = **mapped;
    if (file.size() > static_cast<std::size_t>(INT_MAX)) return nullptr;

    ImFontConfig config;
    config.FontNo = face.face;
    config.MergeMode = merge;
    config.PixelSnapH = true;
    // ImGui bakes the dynamic atlas at the display's pixel density; forcing
    // 2x oversampling made every glyph texture twice the displayed size, and
    // linear minification broke thin CJK strokes on fractional scales.
    config.OversampleH = 1;
    config.OversampleV = 1;
    // The font atlas keeps this pointer for its entire lifetime (cleared only
    // by ClearFonts()/DestroyContext()). The mapping is owned by the caller's
    // FontMappings and unmapped after the context is gone.
    config.FontDataOwnedByAtlas = false;
    // ImGui's API predates const-correctness and only reads the font bytes;
    // the mapping itself is PROT_READ.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
    void* data = const_cast<void*>(file.data());
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF(
        data, static_cast<int>(file.size()), px, &config, ranges);
}

// Slider geometry: the value sits in the last 68 px of the control.
constexpr float kSliderValueWidth = 58.0f;
constexpr float kSliderValueGap = 10.0f;
constexpr float kSliderValueTotal = kSliderValueWidth + kSliderValueGap;

void drawSliderVisual(ImDrawList* draw, ImVec2 pos, float trackWidth,
                      float height, float t, const UiStyle& style,
                      bool hovered) {
    const float cy = pos.y + height * 0.5f;
    const float x0 = pos.x + 1.0f;
    const float x1 = pos.x + trackWidth - 1.0f;
    const float width = x1 - x0;
    const float inset = 10.0f;
    const float kx = x0 + inset + std::max(0.0f, width - inset * 2.0f) * t;

    const ImVec4 track = uiMix(style.palette.windowBg, style.palette.text, 0.16f);
    draw->AddRectFilled(v2(x0, cy - 2.0f), v2(x1, cy + 2.0f), uiU32(track),
                        2.0f);
    if (kx > x0 + 1.0f) {
        draw->AddRectFilled(v2(x0, cy - 2.0f), v2(kx, cy + 2.0f),
                            uiU32(style.palette.accent), 2.0f);
    }
    // Soft shadow + a high-contrast knob (accentText is bg on light accents
    // and white on dark ones, so both themes keep the knob visible).
    draw->AddCircleFilled(v2(kx, cy + 1.5f), hovered ? 9.0f : 8.0f,
                          IM_COL32(0, 0, 0, 55), 24);
    draw->AddCircleFilled(v2(kx, cy), hovered ? 8.0f : 7.0f,
                          uiU32(style.palette.accentText), 24);
    if (hovered) {
        draw->AddCircle(v2(kx, cy), 9.0f,
                        uiU32(uiWithAlpha(style.palette.accent, 0.85f)), 24,
                        1.2f);
    }
}

void drawSliderValue(ImDrawList* draw, ImVec2 pos, float fullWidth,
                     float height, const char* text, const UiStyle& style,
                     bool hovered) {
    ImFont* font = style.fonts.mono ? style.fonts.mono : style.fonts.body;
    const float size = style.fonts.mono ? style.fonts.monoSize
                                       : style.fonts.bodySize;
    const float tw = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x;
    const float x = pos.x + fullWidth - kSliderValueWidth +
                    std::max(0.0f, kSliderValueWidth - tw);
    const float y = pos.y + (height - size) * 0.5f - 1.0f;
    draw->AddText(font, size, v2(x, y),
                  uiU32(hovered ? style.palette.text : style.palette.textDim),
                  text);
}

bool sliderCommon(const char* id, bool isInt, int* intValue, float* floatValue,
                  double lo, double hi, float fullWidth, const UiStyle& style,
                  bool percent) {
    const float width = std::max(90.0f, fullWidth);
    const float trackWidth = std::max(40.0f, width - kSliderValueTotal);
    const double raw = isInt ? static_cast<double>(*intValue)
                             : static_cast<double>(*floatValue);
    const float t = hi > lo
                        ? static_cast<float>(std::clamp((raw - lo) / (hi - lo),
                                                        0.0, 1.0))
                        : 0.0f;

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 5.0f));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, kTransparent);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, kTransparent);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, kTransparent);
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, kTransparent);
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, kTransparent);

    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float height = ImGui::GetFrameHeight();
    const bool hovered = ImGui::IsMouseHoveringRect(
        pos, v2(pos.x + trackWidth, pos.y + height));
    drawSliderVisual(ImGui::GetWindowDrawList(), pos, trackWidth, height, t,
                     style, hovered);

    ImGui::SetNextItemWidth(trackWidth);
    if (isInt) {
        ImGui::SliderInt(id, intValue, static_cast<int>(lo),
                         static_cast<int>(hi), "",
                         ImGuiSliderFlags_AlwaysClamp);
    } else {
        ImGui::SliderFloat(id, floatValue, static_cast<float>(lo),
                           static_cast<float>(hi), "",
                           ImGuiSliderFlags_AlwaysClamp);
    }
    const bool committed = ImGui::IsItemDeactivatedAfterEdit();

    char text[32];
    const double current = isInt ? static_cast<double>(*intValue)
                                 : static_cast<double>(*floatValue);
    if (percent) {
        std::snprintf(text, sizeof(text), "%.0f%%", current * 100.0);
    } else if (isInt) {
        std::snprintf(text, sizeof(text), "%d", *intValue);
    } else {
        std::snprintf(text, sizeof(text), "%.2f",
                      static_cast<double>(*floatValue));
    }
    drawSliderValue(ImGui::GetWindowDrawList(), pos, width, height, text, style,
                    hovered);

    ImGui::PopStyleColor(5);
    ImGui::PopStyleVar();
    return committed;
}

std::string keyToken(uint32_t key) {
    switch (key) {
        case SDLK_GRAVE: return "`";
        case SDLK_MINUS: return "-";
        case SDLK_EQUALS: return "=";
        case SDLK_LEFTBRACKET: return "[";
        case SDLK_RIGHTBRACKET: return "]";
        case SDLK_BACKSLASH: return "\\";
        case SDLK_SEMICOLON: return ";";
        case SDLK_APOSTROPHE: return "'";
        case SDLK_COMMA: return ",";
        case SDLK_PERIOD: return ".";
        case SDLK_SLASH: return "/";
        case SDLK_UP: return "Up";
        case SDLK_DOWN: return "Down";
        case SDLK_LEFT: return "Left";
        case SDLK_RIGHT: return "Right";
        case SDLK_SPACE: return "Space";
        case SDLK_PAGEUP: return "PgUp";
        case SDLK_PAGEDOWN: return "PgDn";
        case SDLK_HOME: return "Home";
        case SDLK_END: return "End";
        case SDLK_INSERT: return "Ins";
        case SDLK_PRINTSCREEN: return "PrtSc";
        case SDLK_RETURN: return "Enter";
        case SDLK_ESCAPE: return "Esc";
        case SDLK_TAB: return "Tab";
        case SDLK_BACKSPACE: return "Bksp";
        case SDLK_DELETE: return "Del";
        default: break;
    }
    if (key >= SDLK_A && key <= SDLK_Z) {
        return std::string(1, static_cast<char>('A' + (key - SDLK_A)));
    }
    if (key >= SDLK_0 && key <= SDLK_9) {
        return std::string(1, static_cast<char>('0' + (key - SDLK_0)));
    }
    std::string name = SDL_GetKeyName(key);
    return name.empty() ? "?" : name;
}

float chipWidth(const char* text, const UiFonts& fonts) {
    ImFont* font = fonts.mono ? fonts.mono : fonts.body;
    const float size = fonts.mono ? fonts.monoSize : fonts.bodySize;
    return font->CalcTextSizeA(size, FLT_MAX, 0.0f, text).x + 12.0f;
}

}  // namespace

ImVec4 uiToVec(uint32_t rgb) {
    return ImVec4(static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f,
                  static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f,
                  static_cast<float>(rgb & 0xFFu) / 255.0f, 1.0f);
}

ImVec4 uiMix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                  a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

ImVec4 uiWithAlpha(ImVec4 color, float alpha) {
    color.w = alpha;
    return color;
}

ImU32 uiU32(const ImVec4& color) {
    return ImGui::ColorConvertFloat4ToU32(color);
}

float uiLuminance(const ImVec4& color) {
    return color.x * 0.2126f + color.y * 0.7152f + color.z * 0.0722f;
}

std::string uiEllipsize(const char* text, float maxWidth) {
    if (!text) return {};
    if (ImGui::CalcTextSize(text).x <= maxWidth) return text;
    std::string out(text);
    static constexpr const char* kEllipsis = "\xE2\x80\xA6";  // …
    while (!out.empty()) {
        // Drop one complete UTF-8 code point from the end.
        std::size_t i = out.size();
        while (i > 0 && (static_cast<unsigned char>(out[i - 1]) & 0xC0) == 0x80) {
            --i;
        }
        if (i > 0) --i;
        out.erase(i);
        if (ImGui::CalcTextSize((out + kEllipsis).c_str()).x <= maxWidth) {
            break;
        }
    }
    return out + kEllipsis;
}

float uiTween(ImGuiID id, float target, float speed) {
    ImGuiStorage* storage = ImGui::GetStateStorage();
    if (!storage) return target;
    float* value = storage->GetFloatRef(id, target);
    const float dt = std::min(ImGui::GetIO().DeltaTime, 0.05f);
    const float k = 1.0f - std::exp(-speed * dt);
    *value += (target - *value) * k;
    if (std::abs(target - *value) < 0.002f) *value = target;
    return *value;
}

UiPalette uiPaletteFromTheme(const Theme& theme) {
    const ImVec4 bg = uiToVec(theme.resolve(theme.defaultBg, 0x000000));
    const ImVec4 fg = uiToVec(theme.resolve(theme.defaultFg, 0xFFFFFF));
    ImVec4 accent = uiToVec(theme.resolve(theme.cursor, 0xFFFFFF));
    const ImVec4 red = uiToVec(theme.resolve(theme.palette[1], 0xE06C75));
    const ImVec4 yellow = uiToVec(theme.resolve(theme.palette[3], 0xE5C07B));

    // A cursor colour that is nearly the background would make the accent
    // disappear (common in custom themes); pull it toward the text colour.
    if (std::abs(uiLuminance(accent) - uiLuminance(bg)) < 0.14f) {
        accent = uiMix(accent, fg, 0.65f);
    }

    UiPalette p;
    p.windowBg = uiWithAlpha(uiMix(bg, fg, 0.012f), 0.982f);
    p.sidebarBg = uiMix(bg, fg, 0.032f);
    p.cardBg = uiMix(bg, fg, 0.048f);
    p.cardBorder = uiWithAlpha(uiMix(bg, fg, 0.115f), 0.9f);
    p.fieldBg = uiMix(bg, fg, 0.072f);
    p.fieldHover = uiMix(bg, fg, 0.105f);
    p.fieldBorder = uiWithAlpha(uiMix(bg, fg, 0.16f), 0.9f);
    p.popupBg = uiMix(bg, fg, 0.07f);
    p.popupBorder = uiMix(bg, fg, 0.15f);
    p.separator = uiWithAlpha(uiMix(bg, fg, 0.105f), 0.85f);
    p.text = fg;
    p.textDim = uiMix(fg, bg, 0.38f);
    p.textFaint = uiMix(fg, bg, 0.56f);
    p.accent = accent;
    p.accentText =
        uiLuminance(accent) > 0.55f ? bg : ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
    p.accentSoft = uiWithAlpha(accent, 0.16f);
    p.rowHover = uiWithAlpha(uiMix(bg, fg, 0.055f), 0.9f);
    p.danger = red;
    p.warning = yellow;
    return p;
}

void uiApplyStyle(const UiPalette& palette) {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 14.0f;
    style.ChildRounding = 12.0f;
    style.FrameRounding = 9.0f;
    style.PopupRounding = 12.0f;
    style.GrabRounding = 10.0f;
    style.ScrollbarRounding = 8.0f;
    style.TabRounding = 8.0f;
    style.WindowPadding = ImVec2(16.0f, 14.0f);
    style.FramePadding = ImVec2(11.0f, 6.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.ScrollbarSize = 8.0f;
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;
    style.TabBorderSize = 0.0f;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = palette.text;
    c[ImGuiCol_TextDisabled] = palette.textFaint;
    c[ImGuiCol_WindowBg] = palette.windowBg;
    c[ImGuiCol_ChildBg] = kTransparent;
    c[ImGuiCol_PopupBg] = palette.popupBg;
    c[ImGuiCol_Border] = palette.popupBorder;
    c[ImGuiCol_BorderShadow] = kTransparent;
    c[ImGuiCol_FrameBg] = palette.fieldBg;
    c[ImGuiCol_FrameBgHovered] = palette.fieldHover;
    c[ImGuiCol_FrameBgActive] = palette.fieldHover;
    c[ImGuiCol_TitleBg] = palette.windowBg;
    c[ImGuiCol_TitleBgActive] = palette.windowBg;
    c[ImGuiCol_TitleBgCollapsed] = palette.windowBg;
    c[ImGuiCol_MenuBarBg] = palette.windowBg;
    c[ImGuiCol_ScrollbarBg] = kTransparent;
    c[ImGuiCol_ScrollbarGrab] =
        uiWithAlpha(uiMix(palette.windowBg, palette.text, 0.20f), 0.55f);
    c[ImGuiCol_ScrollbarGrabHovered] =
        uiWithAlpha(uiMix(palette.windowBg, palette.text, 0.30f), 0.75f);
    c[ImGuiCol_ScrollbarGrabActive] =
        uiWithAlpha(uiMix(palette.windowBg, palette.text, 0.38f), 0.9f);
    c[ImGuiCol_CheckMark] = palette.accent;
    c[ImGuiCol_SliderGrab] = palette.accent;
    c[ImGuiCol_SliderGrabActive] = palette.accent;
    c[ImGuiCol_Button] = palette.fieldBg;
    c[ImGuiCol_ButtonHovered] = palette.fieldHover;
    c[ImGuiCol_ButtonActive] = uiWithAlpha(palette.accent, 0.32f);
    c[ImGuiCol_Header] = palette.accentSoft;
    c[ImGuiCol_HeaderHovered] = uiWithAlpha(palette.accent, 0.12f);
    c[ImGuiCol_HeaderActive] = uiWithAlpha(palette.accent, 0.24f);
    c[ImGuiCol_Separator] = palette.separator;
    c[ImGuiCol_SeparatorHovered] = uiWithAlpha(palette.accent, 0.55f);
    c[ImGuiCol_SeparatorActive] = palette.accent;
    c[ImGuiCol_ResizeGrip] = uiWithAlpha(palette.text, 0.08f);
    c[ImGuiCol_ResizeGripHovered] = uiWithAlpha(palette.text, 0.20f);
    c[ImGuiCol_ResizeGripActive] = uiWithAlpha(palette.accent, 0.55f);
    c[ImGuiCol_Tab] = uiMix(palette.windowBg, palette.text, 0.05f);
    c[ImGuiCol_TabHovered] = uiMix(palette.windowBg, palette.text, 0.14f);
    c[ImGuiCol_TabSelected] = uiMix(palette.windowBg, palette.text, 0.10f);
    c[ImGuiCol_TabSelectedOverline] = palette.accent;
    c[ImGuiCol_TabDimmed] = uiMix(palette.windowBg, palette.text, 0.03f);
    c[ImGuiCol_TabDimmedSelected] =
        uiMix(palette.windowBg, palette.text, 0.08f);
    c[ImGuiCol_TextSelectedBg] = uiWithAlpha(palette.accent, 0.30f);
    c[ImGuiCol_NavCursor] = uiWithAlpha(palette.accent, 0.55f);
    c[ImGuiCol_TableHeaderBg] = palette.fieldBg;
    c[ImGuiCol_TableBorderStrong] = palette.cardBorder;
    c[ImGuiCol_TableBorderLight] = palette.separator;
    c[ImGuiCol_TableRowBg] = kTransparent;
    c[ImGuiCol_TableRowBgAlt] = kTransparent;
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.45f);
}

namespace {

// Contiguous runs over the panel's exact glyph set. ImGui 1.93's dynamic
// atlas still loads any glyph on demand from the merged CJK source, so this
// range is the preload/coverage set for non-dynamic backends and documents
// the baked UI copy instead of preloading a generic common-Chinese table.
const ImWchar* uiGlyphRanges() {
    static const std::vector<ImWchar> ranges = [] {
        const std::vector<std::uint32_t>& codepoints =
            settingsUiGlyphCodepoints();
        std::vector<ImWchar> out;
        for (std::size_t i = 0; i < codepoints.size();) {
            const std::uint32_t first = codepoints[i];
            std::uint32_t last = first;
            while (i + 1 < codepoints.size() &&
                   codepoints[i + 1] == last + 1) {
                ++i;
                last = codepoints[i];
            }
            out.push_back(static_cast<ImWchar>(first));
            out.push_back(static_cast<ImWchar>(last));
            ++i;
        }
        out.push_back(0);
        return out;
    }();
    return ranges.data();
}

}  // namespace

bool uiLoadFonts(UiFonts* fonts, const UiFontSpec& spec,
                 FontMappings* mappings) {
    if (!fonts || !mappings) return false;
    ImGuiIO& io = ImGui::GetIO();
    const ImWchar* cjk = uiGlyphRanges();
    // Keep the candidate vectors alive for the whole function: pointers into
    // them are used while loading.
    const std::vector<FaceSpec> cjkCandidates = cjkFaceCandidates();
    const std::vector<FaceSpec> monoCandidates = monoFaceCandidates();

    std::vector<FaceSpec> uiCandidates;
    if (!spec.path.empty()) {
        if (std::filesystem::exists(spec.path)) {
            uiCandidates.push_back(FaceSpec{spec.path, 0});
        } else {
            logWarn("settings: UI font {} not found; using the system UI "
                    "font", spec.path.c_str());
        }
    }
    const std::vector<FaceSpec> defaults = uiFaceCandidates();
    uiCandidates.insert(uiCandidates.end(), defaults.begin(), defaults.end());

    const float bodyPx =
        static_cast<float>(std::clamp(spec.px, 1, 1024));
    const float scale = bodyPx / 17.0f;
    auto scaled = [scale](float px) {
        return std::max(1.0f, std::round(px * scale));
    };
    fonts->bodySize = bodyPx;
    fonts->smallSize = scaled(14.0f);
    fonts->titleSize = scaled(23.0f);
    fonts->monoSize = scaled(13.0f);

    // A configured file that exists but cannot be parsed falls through to the
    // platform UI faces instead of leaving the panel without text.
    ImFont* body = nullptr;
    const FaceSpec* uiFace = nullptr;
    for (const FaceSpec& face : uiCandidates) {
        body = addFace(face, bodyPx, false, nullptr, mappings);
        if (body) {
            uiFace = &face;
            break;
        }
        logWarn("settings: could not load UI font {}", face.path.c_str());
    }
    if (!uiFace) {
        ImFont* fallback = io.Fonts->AddFontDefault();
        fonts->body = fonts->small = fonts->title = fallback;
        fonts->mono = fallback;
        fonts->monoSize = fonts->bodySize;
        logWarn("settings: no system UI font found; using the ImGui default");
        return false;
    }

    // Merge CJK into the body face; ImGui merges into the most recently added
    // face. The other sizes reuse the same font data and are baked on demand.
    fonts->body = body;
    const FaceSpec* cjkFace = firstExisting(cjkCandidates);
    if (!cjkFace) {
        logWarn("settings: no CJK font found; Chinese labels may be missing");
    } else if (!addFace(*cjkFace, bodyPx, true, cjk, mappings)) {
        logWarn("settings: could not merge CJK font {}",
                cjkFace->path.c_str());
    }
    fonts->small = body;
    fonts->title = body;

    const FaceSpec* monoFace = firstExisting(monoCandidates);
    fonts->mono =
        monoFace
            ? addFace(*monoFace, fonts->monoSize, false, nullptr, mappings)
            : nullptr;
    if (!fonts->mono) {
        fonts->mono = fonts->body;
        fonts->monoSize = fonts->bodySize;
    } else {
        logDebug("settings: mono font {}", monoFace->path.c_str());
    }
    logInfo("settings: UI font {} at {}px", uiFace->path.c_str(), spec.px);
    return true;
}

void uiDrawIcon(ImDrawList* draw, UiIcon icon, ImVec2 center, float size,
                ImU32 color, float thickness) {
    const float h = size * 0.5f;
    const ImVec2 tl(center.x - h, center.y - h);
    const ImVec2 br(center.x + h, center.y + h);
    switch (icon) {
        case UiIcon::Appearance:
            draw->AddCircle(center, h - 0.5f, color, 24, thickness);
            draw->AddCircleFilled(v2(center.x - 2.5f, center.y - 3.0f), 1.4f,
                                  color);
            draw->AddCircleFilled(v2(center.x + 3.0f, center.y - 1.5f), 1.4f,
                                  color);
            draw->AddCircleFilled(v2(center.x - 0.5f, center.y + 3.5f), 1.4f,
                                  color);
            break;
        case UiIcon::Window:
            draw->AddRect(tl, br, color, 2.5f, 0, thickness);
            draw->AddLine(v2(tl.x, tl.y + size * 0.30f),
                          v2(br.x, tl.y + size * 0.30f), color, thickness);
            draw->AddCircleFilled(v2(tl.x + size * 0.20f, tl.y + size * 0.15f),
                                  1.1f, color);
            draw->AddCircleFilled(v2(tl.x + size * 0.33f, tl.y + size * 0.15f),
                                  1.1f, color);
            break;
        case UiIcon::Terminal:
            draw->AddRect(tl, br, color, 2.5f, 0, thickness);
            draw->AddLine(v2(tl.x + size * 0.22f, center.y - 2.0f),
                          v2(center.x - 0.5f, center.y + 1.0f), color,
                          thickness);
            draw->AddLine(v2(center.x - 0.5f, center.y + 1.0f),
                          v2(tl.x + size * 0.22f, center.y + 4.0f), color,
                          thickness);
            draw->AddLine(v2(center.x + 1.0f, center.y + 4.0f),
                          v2(br.x - size * 0.20f, center.y + 4.0f), color,
                          thickness);
            break;
        case UiIcon::Behavior:
            for (int i = 0; i < 3; ++i) {
                const float y = center.y + (static_cast<float>(i) - 1.0f) *
                                                 size * 0.28f;
                draw->AddLine(v2(tl.x, y), v2(br.x, y), color, thickness);
                const float knobX =
                    center.x + (i == 0 ? -2.5f : (i == 1 ? 3.0f : -0.5f));
                draw->AddCircleFilled(v2(knobX, y), 1.8f, color);
            }
            break;
        case UiIcon::Keyboard:
            draw->AddRect(tl, br, color, 2.5f, 0, thickness);
            for (int row = 0; row < 2; ++row) {
                for (int col = 0; col < 3; ++col) {
                    draw->AddCircleFilled(
                        v2(center.x + (static_cast<float>(col) - 1.0f) *
                                          size * 0.22f,
                           center.y - size * 0.15f +
                               static_cast<float>(row) * size * 0.17f),
                        1.0f, color);
                }
            }
            draw->AddLine(v2(center.x - size * 0.22f, center.y + size * 0.22f),
                          v2(center.x + size * 0.22f, center.y + size * 0.22f),
                          color, thickness);
            break;
        case UiIcon::Search:
            draw->AddCircle(v2(center.x - size * 0.08f, center.y - size * 0.08f),
                            size * 0.30f, color, 20, thickness);
            draw->AddLine(v2(center.x + size * 0.16f, center.y + size * 0.16f),
                          v2(br.x, br.y), color, thickness);
            break;
        case UiIcon::Close: {
            const float inset = size * 0.24f;
            draw->AddLine(v2(tl.x + inset, tl.y + inset),
                          v2(br.x - inset, br.y - inset), color, thickness);
            draw->AddLine(v2(br.x - inset, tl.y + inset),
                          v2(tl.x + inset, br.y - inset), color, thickness);
            break;
        }
        case UiIcon::ChevronDown:
            draw->AddLine(v2(center.x - h * 0.55f, center.y - h * 0.18f),
                          v2(center.x, center.y + h * 0.30f), color, thickness);
            draw->AddLine(v2(center.x, center.y + h * 0.30f),
                          v2(center.x + h * 0.55f, center.y - h * 0.18f), color,
                          thickness);
            break;
        case UiIcon::Check:
            draw->AddLine(v2(center.x - h * 0.50f, center.y),
                          v2(center.x - h * 0.12f, center.y + h * 0.38f), color,
                          thickness);
            draw->AddLine(v2(center.x - h * 0.12f, center.y + h * 0.38f),
                          v2(center.x + h * 0.52f, center.y - h * 0.40f), color,
                          thickness);
            break;
        case UiIcon::Warning:
            draw->AddLine(v2(center.x, tl.y),
                          v2(br.x, br.y - size * 0.10f), color, thickness);
            draw->AddLine(v2(br.x, br.y - size * 0.10f),
                          v2(tl.x, br.y - size * 0.10f), color, thickness);
            draw->AddLine(v2(tl.x, br.y - size * 0.10f), v2(center.x, tl.y),
                          color, thickness);
            draw->AddLine(v2(center.x, center.y - size * 0.10f),
                          v2(center.x, center.y + size * 0.12f), color,
                          thickness);
            draw->AddCircleFilled(v2(center.x, center.y + size * 0.24f), 1.3f,
                                  color);
            break;
    }
}

void uiSectionLabel(const UiStyle& style, const char* text) {
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImGui::Dummy(v2(0.0f, 6.0f));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(
        v2(p.x + 3.0f, p.y + style.fonts.smallSize * 0.55f), 2.5f,
        uiU32(style.palette.accent));
    ImGui::PushFont(style.fonts.small, style.fonts.smallSize);
    ImGui::PushStyleColor(ImGuiCol_Text, style.palette.textFaint);
    ImGui::SetCursorScreenPos(v2(p.x + 12.0f, p.y));
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
    ImGui::Dummy(v2(0.0f, 4.0f));
    ImGui::SetCursorScreenPos(v2(start.x, ImGui::GetCursorScreenPos().y));
}

// Card chrome: one padding and one border on every side. A card is sized
// before it is drawn, so uiCardFrame() reports these same values.
constexpr float kCardPadX = 18.0f;
constexpr float kCardPadY = 6.0f;
constexpr float kCardBorder = 1.0f;

ImVec2 uiCardFrame() {
    return v2((kCardPadX + kCardBorder) * 2.0f,
              (kCardPadY + kCardBorder) * 2.0f);
}

void uiCardBegin(const UiStyle& style, const char* id, float height) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, v2(kCardPadX, kCardPadY));
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 12.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildBorderSize, kCardBorder);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, style.palette.cardBg);
    ImGui::PushStyleColor(ImGuiCol_Border, style.palette.cardBorder);
    ImGui::BeginChild(id, ImVec2(0.0f, height),
                      ImGuiChildFlags_Borders |
                          ImGuiChildFlags_AlwaysUseWindowPadding,
                      ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
}

void uiCardEnd() {
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void uiRowBackdrop(ImDrawList* draw, ImVec2 min, ImVec2 max,
                   const UiStyle& style, bool hovered, bool focused) {
    if (hovered) {
        draw->AddRectFilled(min, max, uiU32(style.palette.rowHover), 9.0f);
    }
    if (focused) {
        draw->AddRect(min, max,
                      uiU32(uiWithAlpha(style.palette.accent, 0.65f)), 9.0f, 0,
                      1.5f);
    }
}

void uiToggleSwitch(ImDrawList* draw, ImGuiID animId, ImVec2 pos, bool value,
                    const UiStyle& style, bool hovered) {
    const float t = uiTween(animId, value ? 1.0f : 0.0f, 22.0f);
    const ImVec2 min = pos;
    const ImVec2 max = v2(pos.x + 38.0f, pos.y + 22.0f);
    const ImVec4 offTrack =
        uiMix(style.palette.windowBg, style.palette.text, 0.18f);
    draw->AddRectFilled(min, max, uiU32(uiMix(offTrack, style.palette.accent, t)),
                        11.0f);
    if (hovered) {
        draw->AddRect(min, max,
                      uiU32(uiWithAlpha(style.palette.accent, 0.55f)), 11.0f,
                      0, 1.2f);
    }
    const float cx = pos.x + 11.0f + t * 16.0f;
    const float cy = pos.y + 11.0f;
    const ImVec4 offKnob = uiMix(style.palette.windowBg, style.palette.text, 0.92f);
    const ImVec4 knob = uiMix(offKnob, style.palette.accentText, t);
    draw->AddCircleFilled(v2(cx, cy + 1.2f), 9.2f, IM_COL32(0, 0, 0, 50), 24);
    draw->AddCircleFilled(v2(cx, cy), 8.4f, uiU32(knob), 24);
}

bool uiSliderInt(const char* id, int* value, int lo, int hi, float width,
                 const UiStyle& style, bool percent) {
    return sliderCommon(id, true, value, nullptr, static_cast<double>(lo),
                        static_cast<double>(hi), width, style, percent);
}

bool uiSliderFloat(const char* id, float* value, float lo, float hi,
                   float width, const UiStyle& style, bool percent) {
    return sliderCommon(id, false, nullptr, value, static_cast<double>(lo),
                        static_cast<double>(hi), width, style, percent);
}

bool uiBeginSelect(const char* id, const char* preview, float width,
                   const UiStyle& style) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(11.0f, 6.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, style.palette.fieldBg);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, style.palette.fieldHover);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, style.palette.fieldHover);
    ImGui::PushStyleColor(ImGuiCol_Border, style.palette.fieldBorder);
    ImGui::SetNextItemWidth(width);
    const bool open =
        ImGui::BeginCombo(id, "", ImGuiComboFlags_NoArrowButton |
                                      ImGuiComboFlags_HeightLarge);
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(min, max, true);
    const float ty = (min.y + max.y - style.fonts.bodySize) * 0.5f - 1.0f;
    draw->AddText(style.fonts.body, style.fonts.bodySize,
                  v2(min.x + 11.0f, ty), uiU32(style.palette.text), preview);
    draw->PopClipRect();
    uiDrawIcon(draw, UiIcon::ChevronDown,
               v2(max.x - 16.0f, (min.y + max.y) * 0.5f), 12.0f,
               uiU32(style.palette.textDim), 1.5f);
    return open;
}

void uiEndSelect(bool open) {
    if (open) ImGui::EndCombo();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(3);
}

bool uiPrimaryButton(const char* label, const UiStyle& style, float width,
                     float height) {
    ImGui::PushStyleColor(ImGuiCol_Button, style.palette.accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          uiMix(style.palette.accent, style.palette.text, 0.14f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          uiMix(style.palette.accent, style.palette.text, 0.24f));
    ImGui::PushStyleColor(ImGuiCol_Text, style.palette.accentText);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
    const bool pressed = ImGui::Button(label, v2(width, height));
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
    return pressed;
}

bool uiIconButton(const char* id, UiIcon icon, ImVec2 pos, float box,
                  const UiStyle& style, bool dangerOnHover) {
    ImGui::SetCursorScreenPos(pos);
    const bool pressed = ImGui::InvisibleButton(id, v2(box, box));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool focused = ImGui::IsItemFocused();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const ImVec2 center = v2(pos.x + box * 0.5f, pos.y + box * 0.5f);
    if (hovered || held) {
        ImVec4 fill = uiWithAlpha(style.palette.text, 0.08f);
        if (held) fill = uiWithAlpha(style.palette.accent, 0.20f);
        if (dangerOnHover) fill = uiWithAlpha(style.palette.danger, 0.14f);
        draw->AddCircleFilled(center, box * 0.5f, uiU32(fill), 24);
    }
    if (focused && !hovered) {
        draw->AddCircle(center, box * 0.5f - 0.5f,
                        uiU32(uiWithAlpha(style.palette.accent, 0.65f)), 24,
                        1.2f);
    }
    uiDrawIcon(draw, icon, center, box * 0.52f,
               uiU32(dangerOnHover && (hovered || held) ? style.palette.danger
                                                        : style.palette.textDim),
               1.5f);
    return pressed;
}

std::vector<std::string> uiHotkeyTokens(const std::string& value, bool* valid) {
    HotkeySpec spec;
    const bool ok = !value.empty() && parseHotkey(value, &spec, nullptr);
    if (valid) *valid = ok;
    if (!ok) {
        if (value.empty()) return {};
        return {value};
    }
    std::vector<std::string> tokens;
#if defined(__APPLE__)
    // Text labels rather than ⌘⌃⌥⇧: the mono face used for keycaps does not
    // cover the modifier symbols reliably.
    if (spec.mods & kModSuper) tokens.push_back("Cmd");
    if (spec.mods & kModCtrl) tokens.push_back("Ctrl");
    if (spec.mods & kModAlt) tokens.push_back("Opt");
    if (spec.mods & kModShift) tokens.push_back("Shift");
#else
    if (spec.mods & kModSuper) tokens.push_back("Super");
    if (spec.mods & kModCtrl) tokens.push_back("Ctrl");
    if (spec.mods & kModAlt) tokens.push_back("Alt");
    if (spec.mods & kModShift) tokens.push_back("Shift");
#endif
    tokens.push_back(keyToken(spec.key));
    return tokens;
}

float uiKeycapsWidth(const std::vector<std::string>& tokens,
                     const UiFonts& fonts) {
    float width = 0.0f;
    for (const std::string& token : tokens) {
        width += chipWidth(token.c_str(), fonts) + 4.0f;
    }
    return width > 0.0f ? width - 4.0f : 0.0f;
}

float uiDrawKeycaps(ImDrawList* draw, ImVec2 pos,
                    const std::vector<std::string>& tokens,
                    const UiStyle& style, bool hovered) {
    ImFont* font = style.fonts.mono ? style.fonts.mono : style.fonts.body;
    const float size =
        style.fonts.mono ? style.fonts.monoSize : style.fonts.bodySize;
    const ImU32 textColor = uiU32(style.palette.text);
    const ImVec4 chipBg = uiMix(style.palette.windowBg, style.palette.text, 0.10f);
    const ImVec4 chipBorder =
        hovered ? uiWithAlpha(style.palette.accent, 0.55f)
                : uiMix(style.palette.windowBg, style.palette.text, 0.18f);
    float x = pos.x;
    const float chipH = std::max(22.0f, size + 8.0f);
    for (const std::string& token : tokens) {
        const float w = chipWidth(token.c_str(), style.fonts);
        const ImVec2 min(x, pos.y);
        const ImVec2 max(x + w, pos.y + chipH);
        draw->AddRectFilled(min, max, uiU32(chipBg), 5.0f);
        draw->AddRect(min, max, uiU32(chipBorder), 5.0f, 0, 1.0f);
        const float tw =
            font->CalcTextSizeA(size, FLT_MAX, 0.0f, token.c_str()).x;
        draw->AddText(font, size,
                      v2(x + (w - tw) * 0.5f,
                         pos.y + (chipH - size) * 0.5f - 1.0f),
                      textColor, token.c_str());
        x += w + 4.0f;
    }
    return x > pos.x ? x - pos.x - 4.0f : 0.0f;
}

float uiKeycapWidth(const char* text, const UiFonts& fonts) {
    return chipWidth(text, fonts);
}

void uiTooltip(const char* text) {
    if (!text || !*text) return;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(360.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
    ImGui::PopStyleVar();
}

namespace {

ImFontBaked* bodyBaked() {
    if (!ImGui::GetCurrentContext()) return nullptr;
    ImGuiIO& io = ImGui::GetIO();
    if (!io.Fonts || io.Fonts->Fonts.Size == 0) return nullptr;
    ImFont* font = io.Fonts->Fonts[0];
    if (!font || font->LegacySize <= 0.0f) return nullptr;
    return font->GetFontBaked(font->LegacySize);
}

}  // namespace

bool uiFontRendersGlyph(std::uint32_t codepoint) {
    if (codepoint > 0xFFFFu) return false;
    ImFontBaked* baked = bodyBaked();
    if (!baked) return false;
    const ImWchar c = static_cast<ImWchar>(codepoint);
    if (static_cast<std::uint32_t>(c) != codepoint) return false;
    return baked->FindGlyphNoFallback(c) != nullptr;
}

std::size_t uiLoadedGlyphCount() {
    ImFontBaked* baked = bodyBaked();
    return baked ? static_cast<std::size_t>(baked->Glyphs.Size) : 0;
}

std::size_t uiAtlasTextureWidth() {
    if (!ImGui::GetCurrentContext()) return 0;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (!atlas || !atlas->TexData) return 0;
    return static_cast<std::size_t>(atlas->TexData->Width);
}

std::size_t uiAtlasTextureHeight() {
    if (!ImGui::GetCurrentContext()) return 0;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (!atlas || !atlas->TexData) return 0;
    return static_cast<std::size_t>(atlas->TexData->Height);
}

}  // namespace pt
