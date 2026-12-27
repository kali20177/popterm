#include "ui/SettingsWindow.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_sdlrenderer3.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/ConfigSchema.h"
#include "app/FontCatalog.h"
#include "app/ThemeSelection.h"
#include "core/Hotkey.h"
#include "core/Locale.h"
#include "core/Log.h"
#include "core/Memory.h"
#include "core/PixelDensity.h"
#include "core/WindowHitTest.h"
#include "ui/FontMappings.h"
#include "ui/SettingsCapabilities.h"
#include "ui/SettingsGlyphs.h"
#include "ui/SettingsUi.h"

namespace pt {
namespace {

void copyTo(char* dst, size_t cap, const std::string& src) {
    if (cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

// ImGui 1.93 keeps its baked anti-aliased line and rounded-corner textures in
// the same font atlas as glyphs. Only glyph vertices should be snapped;
// snapping the 9-slice corner or line-strip vertices too would distort those
// shapes. Returns true for any UV that belongs to one of the baked textures.
bool isBakedShapeUv(const ImVec2& uv) {
    const ImDrawListSharedData* shared = ImGui::GetDrawListSharedData();
    if (!shared) return false;
    if (const ImVec4* corners = shared->TexUvCorners) {
        constexpr int kCornerCount =
            IM_DRAWLIST_TEX_CORNERS_ROUNDING_MAX *
            IM_DRAWLIST_TEX_CORNERS_THICKNESS_MAX;
        for (int i = 0; i < kCornerCount; ++i) {
            const ImVec4& r = corners[i];
            if (r.x == 0.0f && r.y == 0.0f && r.z == 0.0f && r.w == 0.0f) {
                continue;
            }
            if ((uv.x == r.x || uv.x == r.z) &&
                (uv.y == r.y || uv.y == r.w)) {
                return true;
            }
        }
    }
    if (const ImVec4* lines = shared->TexUvLines) {
        constexpr int kLineCount =
            IM_DRAWLIST_TEX_LINES_WIDTH_MAX + 1 +
            IM_DRAWLIST_TEX_LINES_DETAILED_WIDTH_COUNT;
        for (int i = 0; i < kLineCount; ++i) {
            const ImVec4& line = lines[i];
            if (line.x == 0.0f && line.y == 0.0f && line.z == 0.0f &&
                line.w == 0.0f) {
                continue;
            }
            const float lo = std::min(line.x, line.y);
            const float hi = std::max(line.x, line.y);
            if (uv.y == line.z && uv.x >= lo && uv.x <= hi) return true;
        }
    }
    return false;
}

// ImGui lays glyphs out in window points and SDL multiplies every vertex by
// the backing ratio. At fractional scales (125%, 150%) glyph quads therefore
// land between backing pixels, and the atlas's linear filter smears thin
// strokes. Snap glyph vertices (non-white, non-baked-shape UVs) to the backing
// pixel grid; solid shapes keep their exact layout.
void snapGlyphVerticesToPixels(ImDrawData* data, float scaleX, float scaleY) {
    if (!data) return;
    const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
    for (ImDrawList* list : data->CmdLists) {
        ImDrawVert* verts = list->VtxBuffer.Data;
        const int count = list->VtxBuffer.Size;
        for (int i = 0; i < count; ++i) {
            ImDrawVert& v = verts[i];
            if (v.uv.x == white.x && v.uv.y == white.y) continue;
            if (isBakedShapeUv(v.uv)) continue;
            v.pos.x = snapToPixelGrid(v.pos.x, scaleX);
            v.pos.y = snapToPixelGrid(v.pos.y, scaleY);
        }
    }
}

// Rows whose value lives in a fixed ImGui text buffer and therefore goes
// through seed()/writeBack().
bool isTextWidget(SettingsWidget widget) {
    return widget == SettingsWidget::Input ||
           widget == SettingsWidget::Hotkey;
}

// Modifier keys only prepare a hotkey capture; the next non-modifier key is
// the one that completes the chord.
bool isModifierKey(SDL_Keycode key) {
    switch (key) {
        case SDLK_LCTRL:
        case SDLK_RCTRL:
        case SDLK_LSHIFT:
        case SDLK_RSHIFT:
        case SDLK_LALT:
        case SDLK_RALT:
        case SDLK_LGUI:
        case SDLK_RGUI:
            return true;
        default:
            return false;
    }
}

// Cached family row: the lower-case keys are built once per scan for the
// dropdown filter.
struct FontRow {
    std::string path;
    std::string family;
    std::string lowerFamily;
    std::string lowerPath;
};

std::string lowerAscii(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

bool containsNoCase(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return true;
    return lowerAscii(haystack).find(needle) != std::string::npos;
}

std::string formatUpdateCheckedTime(std::int64_t ms) {
    if (ms <= 0) return {};
    const std::time_t seconds = static_cast<std::time_t>(ms / 1000);
    std::tm local{};
    if (localtime_r(&seconds, &local) == nullptr) return {};
    char buffer[40];
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &local) == 0) {
        return {};
    }
    return buffer;
}

std::string truncateUtf8(std::string_view text, std::size_t maxBytes) {
    if (text.size() <= maxBytes) return std::string(text);
    std::size_t cut = maxBytes;
    while (cut > 0 &&
           (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    std::string out(text.substr(0, cut));
    out += "…";
    return out;
}

UiIcon tabIcon(SettingsTab tab) {
    switch (tab) {
        case SettingsTab::Appearance: return UiIcon::Appearance;
        case SettingsTab::Window: return UiIcon::Window;
        case SettingsTab::Terminal: return UiIcon::Terminal;
        case SettingsTab::Behavior: return UiIcon::Behavior;
        case SettingsTab::Shortcuts: return UiIcon::Keyboard;
        case SettingsTab::Update: return UiIcon::Update;
        case SettingsTab::None:
        case SettingsTab::Count:
            break;
    }
    return UiIcon::Appearance;
}

struct SearchHit {
    SettingsTab tab = SettingsTab::None;
    const ConfigKey* key = nullptr;
};

constexpr float kSidebarWidth = 220.0f;
constexpr float kRailWidth = 68.0f;
constexpr float kDefaultWidth = 900.0f;
constexpr float kDefaultHeight = 620.0f;
constexpr float kMinWidth = 660.0f;
constexpr float kMinHeight = 400.0f;
constexpr float kHeaderHeight = 64.0f;
constexpr float kHeaderDragThresholdPx = 4.0f;
constexpr float kFooterHeight = 56.0f;
constexpr float kNavItemHeight = 34.0f;
constexpr float kNavGap = 4.0f;
constexpr float kRowPadY = 10.0f;
constexpr float kRowGap = 24.0f;
constexpr float kControlWidth = 280.0f;
constexpr ImVec4 kTransparentField(0.0f, 0.0f, 0.0f, 0.0f);

// Disabled controls keep their shape but fade toward the card background.
UiStyle dimmedStyle(const UiStyle& style) {
    UiStyle out = style;
    const ImVec4 bg = style.palette.windowBg;
    auto dim = [&bg](const ImVec4& color) { return uiMix(color, bg, 0.55f); };
    out.palette.text = dim(style.palette.text);
    out.palette.textDim = dim(style.palette.textDim);
    out.palette.textFaint = dim(style.palette.textFaint);
    out.palette.accent = dim(style.palette.accent);
    out.palette.accentText = dim(style.palette.accentText);
    out.palette.fieldBg = uiMix(style.palette.fieldBg, bg, 0.35f);
    out.palette.fieldHover = out.palette.fieldBg;
    out.palette.fieldBorder = dim(style.palette.fieldBorder);
    return out;
}

}  // namespace

struct SettingsWindow::Impl {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    bool initialized = false;
    // Last title pushed to the host window, so a language switch updates it
    // once instead of on every frame.
    std::string windowTitle;
    // Borderless-window drag. The header item owns the press until it crosses
    // the same 4 pt threshold as the tab bar; the callback then chooses
    // between compositor move, application positioning or no drag. The host
    // window follows the global pointer in application mode, because the
    // ImGui-local delta collapses as soon as the window moves with it.
    enum class DragState { Idle, Pressed, Application, Compositor };
    DragState dragState = DragState::Idle;
    float dragPressX = 0.0f;
    float dragPressY = 0.0f;
    int dragStartWindowX = 0;
    int dragStartWindowY = 0;
    float dragStartMouseX = 0.0f;
    float dragStartMouseY = 0.0f;
    SettingsWindow::WindowMoveCallback startWindowMove;
    // Minimum client size, clamped to the screen at creation time.
    int minWindowW = static_cast<int>(kMinWidth);
    int minWindowH = static_cast<int>(kMinHeight);
    std::string status;
    UpdateUiState updateState;
    UpdateAction pendingUpdateAction = UpdateAction::None;
    ShellIntegrationState shellIntegrationState;
    ShellIntegrationAction pendingShellIntegrationAction =
        ShellIntegrationAction::None;
    // ImGui lays the panel out in window points, while SDL's renderer
    // addresses physical pixels. On a fractional/HiDPI display the two differ
    // (e.g. 1.25x on a 125% display), so the renderer must scale the draw data
    // to the measured ratio; otherwise the panel is drawn at 1x in a larger
    // framebuffer and mouse hit-testing lands off the controls.
    bool renderScaleValid = false;
    float renderScaleX = 1.0f;
    float renderScaleY = 1.0f;
    SettingsCapabilities capabilities;
    bool nativePlacementSupported = true;
    // Stable font-density scale for ImGui's font atlas. The measured backing
    // ratio wobbles with integer window sizes on fractional-scale compositors;
    // smoothing it with the same deadband as the terminal keeps the atlas from
    // re-baking on every size change. The actual render scale above stays
    // exact for geometry and snapping.
    StablePixelDensity fontDensityX;
    StablePixelDensity fontDensityY;
    // Esc is latched from processEvent() before ImGui sees the key, so an
    // active text field cannot swallow it. An open combo popup consumes the
    // first Esc itself, so the panel only closes on the next one.
    bool pendingClose = false;

    // Hotkey capture: the row being recorded, plus the binding that
    // processEvent() captured for the next draw to install (processEvent has
    // no Config draft pointer).
    int captureIndex = -1;
    int capturedIndex = -1;
    std::string capturedText;

    // Candidate font families, scanned once per process and reused across
    // panel opens, and the filter text of the font dropdown.
    FontCatalog fontCatalog;
    bool fontsScanned = false;
    std::vector<FontRow> fontFiles;
    std::array<char, 128> fontFilter{};
    // Read-only mappings backing the current ImGui font atlas. They must
    // outlive the context; clear only after DestroyContext()/ClearFonts().
    FontMappings fontMappings;

    // Text edits live in fixed buffers (ImGui owns the editing state). One
    // buffer per string descriptor keeps seed()/writeBack() table loops
    // instead of a hand-copied field list. `seeded` holds exactly what was
    // copied into each buffer, so writeBack() can leave an untouched value
    // (including one too long for the buffer) alone.
    std::vector<std::array<char, 512>> text;
    std::vector<std::string> seeded;

    UiStyle style;
    UiFontSpec loadedUiFont{};
    SettingsTab activeTab = SettingsTab::Appearance;
    std::array<char, 128> search{};
    bool pendingScrollReset = true;

    float headerHeight() const {
        return std::max(kHeaderHeight, style.fonts.titleSize + 41.0f);
    }

    float footerHeight() const {
        return std::max(kFooterHeight, style.fonts.bodySize + 39.0f);
    }

    float navItemHeight() const {
        return std::max(kNavItemHeight, style.fonts.bodySize + 17.0f);
    }

    void reloadFonts(const UiFontSpec& spec) {
        if (!initialized) return;
        if (spec.path == loadedUiFont.path && spec.px == loadedUiFont.px) {
            return;
        }
        UiFonts fonts;
        ImGuiIO& io = ImGui::GetIO();
        io.Fonts->ClearFonts();
        fontMappings.clear();
        if (!uiLoadFonts(&fonts, spec, &fontMappings)) {
            logWarn("settings: UI fonts fell back to the built-in face");
        }
        style.fonts = fonts;
        loadedUiFont = spec;
    }

    // Destroys the ImGui context and only then releases the font mappings:
    // the atlas reads its font bytes until the context is gone.
    void destroyImGui() {
        ImGui::DestroyContext();
        fontMappings.clear();
        style.fonts = UiFonts{};
        loadedUiFont = {};
    }

    // The panel's own top-level window. It is created hidden and only shown
    // after ImGui is ready, so the first visible frame is complete. It opens
    // inside the popup that launched it and centred on it, with its height
    // capped well below the popup's so the terminal stays visible for live
    // preview. A screen smaller than the preferred size also wins.
    bool createHost(const Rect& screenBounds, const Rect& anchorRect,
                    bool alwaysOnTop) {
        Rect screen = screenBounds;
        if (screen.w <= 0 || screen.h <= 0) {
            SDL_Rect usable{};
            if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable)) {
                screen = Rect{usable.x, usable.y, usable.w, usable.h};
            } else {
                screen = Rect{0, 0, static_cast<int>(kDefaultWidth),
                              static_cast<int>(kDefaultHeight)};
            }
        }
        constexpr float kMargin = 16.0f;
        const float maxW =
            std::max(320.0f, static_cast<float>(screen.w) - kMargin * 2.0f);
        const float maxH =
            std::max(320.0f, static_cast<float>(screen.h) - kMargin * 2.0f);
        const int maxIw = static_cast<int>(maxW);
        const int maxIh = static_cast<int>(maxH);
        minWindowW = std::min(static_cast<int>(kMinWidth), maxIw);
        minWindowH = std::min(static_cast<int>(kMinHeight), maxIh);

        const bool hasAnchor = anchorRect.w > 0 && anchorRect.h > 0;
        int w = static_cast<int>(std::min(kDefaultWidth, maxW));
        int h = static_cast<int>(std::min(kDefaultHeight, maxH));
        if (hasAnchor) {
            // Fit inside the popup, but keep it visibly shorter: matching the
            // popup's height read as a second copy of the terminal and hid the
            // live preview completely. The usable minimum still wins on very
            // small terminals.
            w = std::min(w, anchorRect.w);
            h = std::min(h, anchorRect.h * 4 / 5);
        }
        w = std::clamp(w, minWindowW, maxIw);
        h = std::clamp(h, minWindowH, maxIh);

        int x = screen.x + (screen.w - w) / 2;
        int y = screen.y + (screen.h - h) / 2;
        if (hasAnchor) {
            x = anchorRect.x + (anchorRect.w - w) / 2;
            y = anchorRect.y + (anchorRect.h - h) / 2;
        }
        // Keep the whole window on the usable area even when the anchor sits
        // against a screen edge.
        x = std::clamp(x, screen.x, screen.x + screen.w - w);
        y = std::clamp(y, screen.y, screen.y + screen.h - h);

        // Borderless and transparent: the panel draws its own rounded card,
        // and the platform window chrome (macOS) supplies the native shadow
        // and edge dragging. The system title bar is what the panel replaced.
        window = SDL_CreateWindow(
            "popterm", w, h,
            SDL_WINDOW_HIDDEN | SDL_WINDOW_BORDERLESS |
                SDL_WINDOW_TRANSPARENT | SDL_WINDOW_RESIZABLE |
                SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!window) {
            logWarn("settings: SDL_CreateWindow failed: {}", SDL_GetError());
            return false;
        }
        SDL_SetWindowMinimumSize(window, minWindowW, minWindowH);
        // Pure Wayland rejects SDL_SetWindowPosition for ordinary toplevels;
        // the compositor places the transient child relative to the popup.
        if (nativePlacementSupported &&
            !SDL_SetWindowPosition(window, x, y)) {
            logWarn("settings: SDL_SetWindowPosition failed: {}",
                    SDL_GetError());
        }
        // Resize bands for the frameless window. The header drag is an ImGui
        // item, so this never answers DRAGGABLE. Cocoa ignores RESIZE_* and
        // the platform chrome's AppKit overlay handles the edges instead.
        if (!SDL_SetWindowHitTest(
                window,
                [](SDL_Window* win, const SDL_Point* area,
                   void*) -> SDL_HitTestResult {
                    int ww = 0;
                    int hh = 0;
                    if (!area || !SDL_GetWindowSize(win, &ww, &hh)) {
                        return SDL_HITTEST_NORMAL;
                    }
                    switch (windowHitZone(ww, hh, area->x, area->y,
                                          kResizeEdgePx, kResizeCornerPx)) {
                        case WindowHitZone::Left:
                            return SDL_HITTEST_RESIZE_LEFT;
                        case WindowHitZone::Right:
                            return SDL_HITTEST_RESIZE_RIGHT;
                        case WindowHitZone::Top:
                            return SDL_HITTEST_RESIZE_TOP;
                        case WindowHitZone::Bottom:
                            return SDL_HITTEST_RESIZE_BOTTOM;
                        case WindowHitZone::TopLeft:
                            return SDL_HITTEST_RESIZE_TOPLEFT;
                        case WindowHitZone::TopRight:
                            return SDL_HITTEST_RESIZE_TOPRIGHT;
                        case WindowHitZone::BottomLeft:
                            return SDL_HITTEST_RESIZE_BOTTOMLEFT;
                        case WindowHitZone::BottomRight:
                            return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
                        case WindowHitZone::None:
                            break;
                    }
                    return SDL_HITTEST_NORMAL;
                },
                nullptr)) {
            logWarn("settings: SDL_SetWindowHitTest failed: {}",
                    SDL_GetError());
        }
        // Mirror the terminal's stacking: an always-on-top popup would
        // otherwise cover its own settings window whenever it takes focus.
        // Plain Wayland cannot honor this; skip the no-op SDL call.
        if (capabilities.alwaysOnTop &&
            !SDL_SetWindowAlwaysOnTop(window, alwaysOnTop)) {
            logWarn("settings: SDL_SetWindowAlwaysOnTop failed: {}",
                    SDL_GetError());
        }
        windowTitle = "popterm Settings";
        SDL_SetWindowTitle(window, windowTitle.c_str());
        renderScaleValid = false;
        fontDensityX = {};
        fontDensityY = {};

        renderer = SDL_CreateRenderer(window, nullptr);
        if (!renderer) {
            logWarn("settings: SDL_CreateRenderer failed: {}", SDL_GetError());
            SDL_DestroyWindow(window);
            window = nullptr;
            return false;
        }
        if (const char* name = SDL_GetRendererName(renderer)) {
            logInfo("settings: renderer {}", name);
        }
        if (!SDL_SetRenderVSync(renderer, 1)) {
            logWarn("settings: SDL_SetRenderVSync failed: {}", SDL_GetError());
        }
        return true;
    }

    void destroyHost() {
        windowTitle.clear();
        dragState = DragState::Idle;
        if (renderer) {
            SDL_DestroyRenderer(renderer);
            renderer = nullptr;
        }
        if (window) {
            SDL_DestroyWindow(window);
            window = nullptr;
        }
    }

    // Drops everything the closed panel no longer needs: the font catalog
    // rows, fixed text buffers and status strings would otherwise retain peak
    // capacity for the resident process's lifetime. ImGui's context (including
    // the CJK font atlas) is already destroyed by SettingsWindow::shutdown().
    void releaseTransientMemory() {
        releaseCapacity(fontFiles);
        releaseCapacity(text);
        releaseCapacity(seeded);
        releaseCapacity(status);
        releaseCapacity(capturedText);
        releaseCapacity(windowTitle);
        fontFilter = {};
        search = {};
        status.clear();
        capturedText.clear();
        windowTitle.clear();
        capturedIndex = -1;
        captureIndex = -1;
        pendingClose = false;
        pendingScrollReset = true;
        activeTab = SettingsTab::Appearance;
        dragState = DragState::Idle;
        dragPressX = 0.0f;
        dragPressY = 0.0f;
        dragStartWindowX = 0;
        dragStartWindowY = 0;
        dragStartMouseX = 0.0f;
        dragStartMouseY = 0.0f;
        loadedUiFont = UiFontSpec{};
        style = UiStyle{};
        renderScaleValid = false;
        renderScaleX = 1.0f;
        renderScaleY = 1.0f;
        fontDensityX = {};
        fontDensityY = {};
        shellIntegrationState = {};
        pendingShellIntegrationAction = ShellIntegrationAction::None;
    }

    // ImGui_ImplSDL3_NewFrame() fills io.DisplayFramebufferScale with the raw
    // pixels/points ratio every frame, and ImGui 1.93 keys baked fonts on that
    // exact float. Keep the font density on the resolved display scale while
    // leaving the measured ratio available in syncRenderScale() for geometry.
    void stabilizeFramebufferScale() {
        ImGuiIO& io = ImGui::GetIO();
        // A minimized window reports DisplaySize 0 and a 1x scale; keep the
        // resolved density of the display it will return to.
        if (io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f) {
            const float measuredX = io.DisplayFramebufferScale.x;
            const float measuredY = io.DisplayFramebufferScale.y;
            const bool changedX = fontDensityX.update(measuredX);
            const bool changedY = fontDensityY.update(measuredY);
            if (changedX || changedY) {
                logDebug("settings: font density {:.2f}x{:.2f} (backing "
                         "{:.3f}x{:.3f})",
                         static_cast<double>(fontDensityX.density),
                         static_cast<double>(fontDensityY.density),
                         static_cast<double>(measuredX),
                         static_cast<double>(measuredY));
            }
        }
        io.DisplayFramebufferScale =
            ImVec2(fontDensityX.density, fontDensityY.density);
    }

    // ImGui's draw data is in window points; the SDL renderer addresses
    // backing pixels. Keep the renderer scale equal to the measured ratio so
    // both the geometry and the mouse hit-testing use the same coordinates.
    void syncRenderScale() {
        if (!window || !renderer) return;
        int pointsW = 0;
        int pointsH = 0;
        int pixelsW = 0;
        int pixelsH = 0;
        if (!SDL_GetWindowSize(window, &pointsW, &pointsH) ||
            !SDL_GetWindowSizeInPixels(window, &pixelsW, &pixelsH)) {
            return;
        }
        if (pointsW <= 0 || pointsH <= 0 || pixelsW <= 0 || pixelsH <= 0) {
            return;
        }
        const float scaleX = pixelsPerPoint(pointsW, pixelsW);
        const float scaleY = pixelsPerPoint(pointsH, pixelsH);
        if (renderScaleValid && scaleX == renderScaleX &&
            scaleY == renderScaleY) {
            return;
        }
        if (!SDL_SetRenderScale(renderer, scaleX, scaleY)) {
            logWarn("settings: SDL_SetRenderScale failed: {}", SDL_GetError());
        }
        renderScaleValid = true;
        renderScaleX = scaleX;
        renderScaleY = scaleY;
        float centerX = 0.0f;
        float centerY = 0.0f;
        if (!SDL_RenderCoordinatesFromWindow(
                renderer, static_cast<float>(pointsW) / 2.0f,
                static_cast<float>(pointsH) / 2.0f, &centerX, &centerY)) {
            logWarn("settings: SDL_RenderCoordinatesFromWindow failed: {}",
                    SDL_GetError());
        }
        logDebug("settings: render scale {:.2f}x{:.2f} ({}x{} points, {}x{} "
                 "pixels, center maps to {:.1f},{:.1f})",
                 static_cast<double>(scaleX), static_cast<double>(scaleY),
                 pointsW, pointsH, pixelsW, pixelsH,
                 static_cast<double>(centerX), static_cast<double>(centerY));
    }

    // A compositor move owns the pointer until the gesture ends, and some
    // compositors end it without delivering the pointer-up. Clear the ImGui
    // mouse state immediately so the drag item cannot stay active and the
    // next click still starts from a released button. The synthetic release
    // also clears the SDL3 backend's internal button mask without touching
    // SDL's real mouse state.
    void clearImGuiMouseAfterCompositorMove() {
        ImGui::GetIO().ClearInputMouse();
        SDL_Event up{};
        up.type = SDL_EVENT_MOUSE_BUTTON_UP;
        up.button.windowID = window ? SDL_GetWindowID(window) : 0;
        up.button.button = SDL_BUTTON_LEFT;
        up.button.down = false;
        ImGui_ImplSDL3_ProcessEvent(&up);
    }

    // Call immediately after submitting the header drag item.
    void dragHostWindow() {
        if (!window) return;
        if (ImGui::IsItemActivated()) {
            dragState = DragState::Idle;
            if (ImGui::IsItemActive() &&
                ImGui::IsMouseDown(ImGuiMouseButton_Left) &&
                ImGui::IsMousePosValid()) {
                const ImVec2 mouse = ImGui::GetIO().MousePos;
                dragPressX = mouse.x;
                dragPressY = mouse.y;
                dragState = DragState::Pressed;
            }
        }
        if (!ImGui::IsItemActive()) {
            dragState = DragState::Idle;
            return;
        }
        if (dragState == DragState::Pressed) {
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            if (!ImGui::IsMousePosValid(&mouse)) return;
            const float dx = mouse.x - dragPressX;
            const float dy = mouse.y - dragPressY;
            if (dx * dx + dy * dy <=
                kHeaderDragThresholdPx * kHeaderDragThresholdPx) {
                return;
            }
            const WindowDragMode mode =
                startWindowMove ? startWindowMove(window)
                                : WindowDragMode::Disabled;
            if (mode == WindowDragMode::Compositor) {
                dragState = DragState::Compositor;
                clearImGuiMouseAfterCompositorMove();
                return;
            }
            if (mode == WindowDragMode::Application) {
                float mx = 0.0f;
                float my = 0.0f;
                const SDL_MouseButtonFlags buttons =
                    SDL_GetGlobalMouseState(&mx, &my);
                if ((buttons & SDL_BUTTON_LMASK) == 0 ||
                    !SDL_GetWindowPosition(window, &dragStartWindowX,
                                           &dragStartWindowY)) {
                    dragState = DragState::Idle;
                    return;
                }
                dragStartMouseX = mx;
                dragStartMouseY = my;
                dragState = DragState::Application;
                return;
            }
            dragState = DragState::Idle;
            return;
        }
        if (dragState == DragState::Application) {
            float mx = 0.0f;
            float my = 0.0f;
            const SDL_MouseButtonFlags buttons =
                SDL_GetGlobalMouseState(&mx, &my);
            if ((buttons & SDL_BUTTON_LMASK) == 0) {
                dragState = DragState::Idle;
                return;
            }
            SDL_SetWindowPosition(
                window,
                dragStartWindowX +
                    static_cast<int>(std::lround(mx - dragStartMouseX)),
                dragStartWindowY +
                    static_cast<int>(std::lround(my - dragStartMouseY)));
        }
    }

    void ensureBuffers() {
        if (text.size() != configKeys().size()) {
            text.resize(configKeys().size());
            seeded.resize(configKeys().size());
        }
    }

    std::array<char, 512>& buffer(const ConfigKey& key) {
        ensureBuffers();
        return text[configKeyIndex(key)];
    }

    void seed(const Config& cfg,
              SettingsTab initialTab = SettingsTab::Appearance) {
        ensureBuffers();
        for (std::size_t i = 0; i < configKeys().size(); ++i) {
            const ConfigKey& key = configKeys()[i];
            text[i][0] = '\0';
            seeded[i].clear();
            if (const std::string* value = configStringField(cfg, key)) {
                copyTo(text[i].data(), text[i].size(), *value);
                seeded[i] = text[i].data();
                if (isTextWidget(key.widget) &&
                    value->size() >= text[i].size()) {
                    // The buffer cannot show the whole value. It is preserved
                    // verbatim unless the row is edited, but say so in the log
                    // because the panel now shows a prefix.
                    logWarn("settings: {} is longer than {} bytes and is "
                            "shown truncated",
                            configKeyName(key).c_str(), text[i].size() - 1);
                }
            }
        }
        status.clear();
        pendingClose = false;
        captureIndex = -1;
        capturedIndex = -1;
        capturedText.clear();
        fontFilter[0] = '\0';
        search[0] = '\0';
        activeTab = initialTab;
        pendingScrollReset = true;
    }

    void writeBack(Config* cfg) {
        // Only descriptors that own an editable text row are written back:
        // theme name/file are edited by the combo directly, and enum-backed
        // string fields (language) are written by enumSet. Copying their
        // seeded buffer would undo this frame's selection.
        ensureBuffers();
        for (std::size_t i = 0; i < configKeys().size(); ++i) {
            const ConfigKey& key = configKeys()[i];
            if (!isTextWidget(key.widget)) continue;
            // An untouched buffer must not overwrite the draft: the seeded
            // value may have been longer than the fixed editor buffer, and
            // applying an unrelated row used to persist the truncation.
            if (seeded[i] == text[i].data()) continue;
            if (std::string* target = configStringField(*cfg, key)) {
                *target = text[i].data();
            }
        }
    }

    std::vector<SearchHit> collectSearchHits(const Config& cfg,
                                             bool chinese) const {
        std::vector<SearchHit> hits;
        const std::string needle = lowerAscii(search.data());
        if (needle.empty()) return hits;
        for (int t = 1; t < std::to_underlying(SettingsTab::Count); ++t) {
            const auto tab = static_cast<SettingsTab>(t);
            const bool tabMatch =
                containsNoCase(settingsTabTitle(tab, chinese), needle);
            for (const ConfigKey* key : settingsKeys(tab)) {
                if (key->widget == SettingsWidget::ThemeFileInfo &&
                    cfg.themeFile.empty()) {
                    continue;
                }
                bool match = tabMatch;
                if (!match && key->labelEn) {
                    match = containsNoCase(key->labelEn, needle);
                }
                if (!match && key->labelZh) {
                    match = containsNoCase(key->labelZh, needle);
                }
                if (!match) {
                    match = containsNoCase(configKeyName(*key), needle);
                }
                if (!match && key->group != SettingsGroup::None) {
                    if (const char* label =
                            settingsGroupLabel(key->group, chinese)) {
                        match = containsNoCase(label, needle);
                    }
                }
                if (match) hits.push_back(SearchHit{tab, key});
            }
        }
        return hits;
    }

    void scanFonts() {
        // The directory scan is cached in fontCatalog; the row list is
        // rebuilt because closing the panel releases its capacity.
        const bool firstScan = !fontsScanned;
        fontsScanned = true;
        const std::vector<FontFamily>& families = fontCatalog.families();
        fontFiles.clear();
        fontFiles.reserve(families.size());
        for (const FontFamily& family : families) {
            fontFiles.push_back(FontRow{family.path, family.family,
                                        lowerAscii(family.family),
                                        lowerAscii(family.path)});
        }
        if (firstScan) {
            logInfo("settings: {} font families discovered", fontFiles.size());
        }
    }

    bool fontCombo(std::string* currentPath, const std::string& id,
                   bool uiFont, bool chinese, float width, bool* hovered) {
        const char* defaultLabel =
            uiFont ? settingsUiText(SettingsUiText::SystemUiFont, chinese)
                   : settingsUiText(SettingsUiText::SystemFont, chinese);
        const float rowH = std::max(26.0f, style.fonts.bodySize + 8.0f);
        std::string preview = defaultLabel;
        std::string currentFamily;
        if (!currentPath->empty()) {
            currentFamily = fontFamilyName(*currentPath);
            preview = currentFamily;
        }
        const std::string lowerCurrent = lowerAscii(currentFamily);

        bool changed = false;
        const bool open = uiBeginSelect(id.c_str(), preview.c_str(), width,
                                        style);
        if (hovered) *hovered = ImGui::IsItemHovered();
        if (open) {
            const std::string filterId = id + ".filter";
            if (ImGui::IsWindowAppearing()) {
                fontFilter[0] = '\0';
                // Put the caret in the filter so opening the list is enough to
                // narrow it down; the selected row stays reachable with the
                // mouse.
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint(
                filterId.c_str(),
                settingsUiText(SettingsUiText::FontFilter, chinese),
                fontFilter.data(), fontFilter.size());
            ImGui::Spacing();

            auto row = [&](const std::string& label, const std::string& path,
                           bool selected) {
                ImGui::PushID(path.c_str());
                if (ImGui::Selectable(label.c_str(), selected,
                                      ImGuiSelectableFlags_None,
                                      ImVec2(0.0f, rowH))) {
                    if (*currentPath != path) {
                        *currentPath = path;
                        changed = true;
                    }
                    ImGui::CloseCurrentPopup();
                }
                if (!path.empty() && ImGui::IsItemHovered()) {
                    uiTooltip(path.c_str());
                }
                ImGui::PopID();
            };

            row(defaultLabel, "", currentPath->empty());

            // A family from outside the scanned folders (custom install,
            // older config) stays visible and selected instead of vanishing
            // from the list.
            bool currentScanned = false;
            if (!currentPath->empty()) {
                for (const FontRow& entry : fontFiles) {
                    if (entry.lowerFamily == lowerCurrent) {
                        currentScanned = true;
                        break;
                    }
                }
            }
            if (!currentPath->empty() && !currentScanned) {
                row(currentFamily +
                        settingsUiText(SettingsUiText::CustomSuffix, chinese),
                    *currentPath, true);
            }

            const std::string needle = lowerAscii(fontFilter.data());
            bool matched = false;
            for (const FontRow& entry : fontFiles) {
                if (!needle.empty() &&
                    entry.lowerFamily.find(needle) == std::string::npos &&
                    entry.lowerPath.find(needle) == std::string::npos) {
                    continue;
                }
                matched = true;
                row(entry.family, entry.path, lowerCurrent == entry.lowerFamily);
            }
            if (!needle.empty() && !matched) {
                ImGui::TextDisabled("%s",
                                    settingsUiText(
                                        SettingsUiText::NoMatchingFonts,
                                        chinese));
            }
        }
        uiEndSelect(open);
        return changed;
    }

    void drawPresetDots(const Theme& theme, ImVec2 min, ImVec2 max) {
        const uint32_t colors[6] = {
            theme.resolve(theme.defaultBg, 0x000000),
            theme.resolve(theme.defaultFg, 0xFFFFFF),
            theme.resolve(theme.cursor, 0xFFFFFF),
            theme.resolve(theme.palette[1], 0xE06C75),
            theme.resolve(theme.palette[2], 0x98C379),
            theme.resolve(theme.palette[4], 0x61AFEF),
        };
        ImDrawList* draw = ImGui::GetWindowDrawList();
        float x = max.x - 12.0f - 5.0f * 13.0f;
        const float y = (min.y + max.y) * 0.5f;
        for (uint32_t rgb : colors) {
            draw->AddCircleFilled(ImVec2(x, y), 4.0f, uiU32(uiToVec(rgb)), 16);
            x += 13.0f;
        }
    }

    bool themeCombo(Config& cfg, bool chinese, float width, bool* hovered) {
        const char* customLabel =
            settingsUiText(SettingsUiText::CustomTheme, chinese);
        const std::vector<ThemeChoice> choices = themeChoices(customLabel);
        const int selected = themeSelection(cfg);
        const char* preview =
            selected >= 0 && selected < static_cast<int>(choices.size())
                ? choices[static_cast<std::size_t>(selected)].label.c_str()
                : customLabel;

        bool changed = false;
        const bool open = uiBeginSelect("##theme", preview, width, style);
        if (hovered) *hovered = ImGui::IsItemHovered();
        if (open) {
            for (int i = 0; i < static_cast<int>(choices.size()); ++i) {
                ImGui::PushID(i);
                const bool isSelected = i == selected;
                if (isSelected) {
                    ImGui::PushStyleColor(ImGuiCol_Text, style.palette.accent);
                }
                if (ImGui::Selectable(choices[static_cast<std::size_t>(i)]
                                          .label.c_str(),
                                      isSelected, ImGuiSelectableFlags_None,
                                      ImVec2(0.0f,
                                             std::max(30.0f,
                                                      style.fonts.bodySize +
                                                          12.0f)))) {
                    selectThemeChoice(
                        &cfg,
                        choices[static_cast<std::size_t>(i)].preset);
                    changed = true;
                    ImGui::CloseCurrentPopup();
                }
                if (isSelected) ImGui::PopStyleColor();
                Theme previewTheme = cfg.theme;
                const int preset = choices[static_cast<std::size_t>(i)].preset;
                if (preset >= 0) applyThemePreset(preset, &previewTheme);
                drawPresetDots(previewTheme, ImGui::GetItemRectMin(),
                               ImGui::GetItemRectMax());
                ImGui::PopID();
            }
        }
        uiEndSelect(open);
        return changed;
    }

    void drawThemeSwatches(const Theme& theme) {
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const float avail = ImGui::GetContentRegionAvail().x;
        ImGui::Dummy(ImVec2(avail, 34.0f));

        std::array<uint32_t, 4 + kThemePaletteSize> colors{};
        colors[0] = theme.resolve(theme.defaultBg, 0x000000);
        colors[1] = theme.resolve(theme.defaultFg, 0xFFFFFF);
        colors[2] = theme.resolve(theme.cursor, 0xFFFFFF);
        colors[3] = theme.resolve(theme.selection, 0x585B70);
        for (int i = 0; i < kThemePaletteSize; ++i) {
            colors[static_cast<std::size_t>(4 + i)] =
                theme.resolve(theme.palette[i], 0x808080);
        }

        constexpr int kCount = 4 + kThemePaletteSize;
        constexpr float kGap = 3.0f;
        const float chipW = (avail - kGap * (kCount - 1)) / kCount;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        for (int i = 0; i < kCount; ++i) {
            const ImVec2 min(start.x + static_cast<float>(i) * (chipW + kGap),
                             start.y + 8.0f);
            const ImVec2 max(min.x + chipW, min.y + 18.0f);
            draw->AddRectFilled(min, max, uiU32(uiToVec(colors[i])), 4.0f);
            if (ImGui::IsMouseHoveringRect(min, max)) {
                const uint32_t rgb = colors[i];
                char hex[16];
                std::snprintf(hex, sizeof(hex), "#%02X%02X%02X",
                              (rgb >> 16) & 0xFFu, (rgb >> 8) & 0xFFu,
                              rgb & 0xFFu);
                uiTooltip(hex);
            }
        }
    }

    bool hotkeyRow(const ConfigKey& key, std::array<char, 512>& value,
                   bool chinese, float controlWidth, bool* fieldHovered) {
        const int index = static_cast<int>(configKeyIndex(key));
        bool changed = false;
        if (capturedIndex == index) {
            copyTo(value.data(), value.size(), capturedText);
            capturedIndex = -1;
            capturedText.clear();
            changed = true;
        }

        const bool capturing = captureIndex == index;
        const float fieldW = controlWidth - 30.0f;
        const float fieldH = std::max(26.0f, style.fonts.bodySize + 9.0f);
        const ImVec2 fieldPos = ImGui::GetCursorScreenPos();
        const ImVec2 fieldMax(fieldPos.x + fieldW, fieldPos.y + fieldH);
        ImDrawList* draw = ImGui::GetWindowDrawList();

        ImGui::SetCursorScreenPos(fieldPos);
        const bool pressed = ImGui::InvisibleButton(
            ("##bind" + configKeyName(key)).c_str(), ImVec2(fieldW, fieldH));
        const bool hovered = ImGui::IsItemHovered();
        const bool focused = ImGui::IsItemFocused();
        if (fieldHovered) *fieldHovered = hovered;

        draw->AddRectFilled(fieldPos, fieldMax,
                            uiU32(capturing ? style.palette.accentSoft
                                            : style.palette.fieldBg),
                            7.0f);
        ImVec4 border = style.palette.fieldBorder;
        if (capturing) {
            const float pulse =
                0.6f + 0.4f * std::sin(ImGui::GetTime() * 5.0f);
            border = uiWithAlpha(style.palette.accent, pulse);
        } else if (hovered) {
            border = uiWithAlpha(style.palette.accent, 0.55f);
        }
        draw->AddRect(fieldPos, fieldMax, uiU32(border), 7.0f, 0,
                      capturing ? 1.6f : 1.0f);
        if (focused && !hovered) {
            draw->AddRect(fieldPos, fieldMax,
                          uiU32(uiWithAlpha(style.palette.accent, 0.5f)), 7.0f,
                          0, 1.5f);
        }

        draw->PushClipRect(fieldPos, fieldMax, true);
        if (capturing) {
            const char* text =
                settingsUiText(SettingsUiText::PressKeys, chinese);
            draw->AddText(style.fonts.small, style.fonts.smallSize,
                          ImVec2(fieldPos.x + 10.0f,
                                 fieldPos.y +
                                     (fieldH - style.fonts.smallSize) * 0.5f -
                                     1.0f),
                          uiU32(style.palette.accent), text);
        } else if (value[0] == '\0') {
            const char* text =
                settingsUiText(SettingsUiText::NotSet, chinese);
            draw->AddText(style.fonts.small, style.fonts.smallSize,
                          ImVec2(fieldPos.x + 10.0f,
                                 fieldPos.y +
                                     (fieldH - style.fonts.smallSize) * 0.5f -
                                     1.0f),
                          uiU32(style.palette.textFaint), text);
        } else {
            bool valid = false;
            const std::vector<std::string> tokens =
                uiHotkeyTokens(value.data(), &valid);
            if (valid) {
                const float chipH = std::max(22.0f, style.fonts.monoSize + 8.0f);
                uiDrawKeycaps(
                    draw,
                    ImVec2(fieldPos.x + 8.0f,
                           fieldPos.y + (fieldH - chipH) * 0.5f),
                    tokens, style, hovered);
            } else {
                draw->AddText(style.fonts.small, style.fonts.smallSize,
                              ImVec2(fieldPos.x + 10.0f,
                                     fieldPos.y +
                                         (fieldH - style.fonts.smallSize) * 0.5f -
                                         1.0f),
                              uiU32(style.palette.warning), value.data());
            }
        }
        draw->PopClipRect();

        if (pressed && !capturing) captureIndex = index;

        if (value[0] != '\0' && !capturing) {
            if (uiIconButton(("##clear" + configKeyName(key)).c_str(),
                             UiIcon::Close,
                             ImVec2(fieldPos.x + fieldW + 6.0f,
                                    fieldPos.y + 1.0f),
                             24.0f, style, true)) {
                value[0] = '\0';
                captureIndex = -1;
                changed = true;
            }
            if (ImGui::IsItemHovered()) {
                uiTooltip(
                    settingsUiText(SettingsUiText::ClearBinding, chinese));
            }
        }
        return changed;
    }

    struct RowMetrics {
        float controlW = 0.0f;
        float labelW = 0.0f;
        float labelH = 0.0f;
        float controlH = 0.0f;
        float rowH = 0.0f;
    };

    // One place computes the row geometry, so a card can be sized before it
    // is drawn (auto-resizing children otherwise lag one frame and shift the
    // whole page on open).
    RowMetrics measureRow(const ConfigKey& key, bool chinese,
                          float avail) const {
        const SettingsWidget widget = key.widget;
        const bool toggleRow = widget == SettingsWidget::Checkbox;
        float controlW = kControlWidth;
        if (toggleRow) {
            controlW = 38.0f;
        } else if (widget == SettingsWidget::FontPicker ||
                   widget == SettingsWidget::Hotkey ||
                   widget == SettingsWidget::Input) {
            controlW = 300.0f;
        }
        if (!toggleRow) {
            controlW = std::min(controlW, std::max(180.0f, avail * 0.55f));
        }
        const float labelW = std::max(120.0f, avail - controlW - kRowGap);

        const char* label = chinese ? key.labelZh : key.labelEn;
        float labelH = 0.0f;
        ImGui::PushFont(style.fonts.body, style.fonts.bodySize);
        labelH = ImGui::CalcTextSize(label, nullptr, false, labelW).y;
        ImGui::PopFont();

        const float bodyPx = style.fonts.bodySize;
        float controlH = std::max(25.0f, bodyPx + 8.0f);
        switch (widget) {
            case SettingsWidget::Checkbox: controlH = 22.0f; break;
            case SettingsWidget::Combo:
            case SettingsWidget::FontPicker:
            case SettingsWidget::ThemePicker:
            case SettingsWidget::Input:
                controlH = std::max(27.0f, bodyPx + 10.0f);
                break;
            case SettingsWidget::Hotkey:
                controlH = std::max(26.0f, bodyPx + 9.0f);
                break;
            case SettingsWidget::ThemeFileInfo:
                controlH = std::max(20.0f, style.fonts.smallSize + 6.0f);
                break;
            default: break;
        }
        return RowMetrics{controlW, labelW, labelH, controlH,
                          std::max(labelH, controlH) + kRowPadY * 2.0f};
    }

    bool drawRow(Config& cfg, const ConfigKey& key, bool chinese, bool last) {
        if (key.widget == SettingsWidget::None) return false;
        if (key.widget == SettingsWidget::ThemeFileInfo &&
            cfg.themeFile.empty()) {
            return false;
        }

        const SettingsRowGate gate = settingsRowGate(key, capabilities);
        const bool enabled = gate.enabled;
        const char* label = chinese ? key.labelZh : key.labelEn;
        const std::string& tooltipText =
            chinese ? gate.tooltipZh : gate.tooltipEn;
        const char* tooltip =
            tooltipText.empty() ? nullptr : tooltipText.c_str();
        const std::string id = "##" + configKeyName(key);
        const SettingsWidget widget = key.widget;
        const bool toggleRow = widget == SettingsWidget::Checkbox;

        const ImVec2 rowPos = ImGui::GetCursorScreenPos();
        const float avail = ImGui::GetContentRegionAvail().x;
        const RowMetrics metrics = measureRow(key, chinese, avail);
        const float controlW = metrics.controlW;
        const float labelW = metrics.labelW;
        const float labelH = metrics.labelH;
        const float controlH = metrics.controlH;
        const float rowH = metrics.rowH;
        const UiStyle rowStyle = enabled ? style : dimmedStyle(style);

        bool changed = false;
        bool rowHovered =
            ImGui::IsWindowHovered() &&
            ImGui::IsMouseHoveringRect(
                rowPos, ImVec2(rowPos.x + avail, rowPos.y + rowH));
        if (toggleRow) {
            ImGui::SetCursorScreenPos(rowPos);
            const bool pressed =
                ImGui::InvisibleButton(id.c_str(), ImVec2(avail, rowH));
            rowHovered = ImGui::IsItemHovered();
            const bool focused = ImGui::IsItemFocused();
            const ImGuiID switchId = ImGui::GetItemID();
            if (pressed && enabled) {
                if (bool* value = configBoolField(cfg, key)) {
                    *value = !*value;
                    changed = true;
                }
            }
            if (enabled && (rowHovered || focused)) {
                uiRowBackdrop(ImGui::GetWindowDrawList(), rowPos,
                              ImVec2(rowPos.x + avail, rowPos.y + rowH),
                              style, rowHovered, focused && !rowHovered);
            }
            const bool on = configBoolField(cfg, key)
                                ? *configBoolField(cfg, key)
                                : false;
            uiToggleSwitch(ImGui::GetWindowDrawList(), switchId,
                           ImVec2(rowPos.x + avail - 38.0f,
                                  rowPos.y + (rowH - 22.0f) * 0.5f),
                           on, rowStyle, rowHovered && enabled);
        }

        const float textY = rowPos.y + (rowH - labelH) * 0.5f;
        ImGui::SetCursorScreenPos(ImVec2(rowPos.x, textY));
        ImGui::PushFont(style.fonts.body, style.fonts.bodySize);
        ImGui::PushStyleColor(ImGuiCol_Text, enabled ? style.palette.text
                                                     : style.palette.textFaint);
        ImGui::PushTextWrapPos(rowPos.x + labelW);
        ImGui::TextUnformatted(label);
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::PopFont();

        bool controlHovered = false;
        if (!toggleRow) {
            const float controlX = rowPos.x + avail - controlW;
            const float controlY = rowPos.y + (rowH - controlH) * 0.5f;
            ImGui::SetCursorScreenPos(ImVec2(controlX, controlY));
            if (!enabled) ImGui::BeginDisabled();

            switch (widget) {
                case SettingsWidget::SliderInt: {
                    if (int* value = configIntField(cfg, key)) {
                        changed = uiSliderInt(
                            id.c_str(), value, static_cast<int>(key.uiMin),
                            static_cast<int>(key.uiMax), controlW, rowStyle);
                        controlHovered = ImGui::IsItemHovered();
                    }
                    break;
                }
                case SettingsWidget::SliderFloat: {
                    if (float* value = configFloatField(cfg, key)) {
                        const bool percent =
                            std::string_view(key.key) == "opacity";
                        changed = uiSliderFloat(
                            id.c_str(), value, static_cast<float>(key.uiMin),
                            static_cast<float>(key.uiMax), controlW, rowStyle,
                            percent);
                        controlHovered = ImGui::IsItemHovered();
                    }
                    break;
                }
                case SettingsWidget::ScrollbackMb: {
                    // The config stores bytes; the panel works in whole MB.
                    if (int* value = configIntField(cfg, key)) {
                        int mb = *value / (1024 * 1024);
                        changed = uiSliderInt(id.c_str(), &mb,
                                              static_cast<int>(key.uiMin),
                                              static_cast<int>(key.uiMax),
                                              controlW, rowStyle);
                        *value = mb * 1024 * 1024;
                        controlHovered = ImGui::IsItemHovered();
                    }
                    break;
                }
                case SettingsWidget::Combo: {
                    if (!key.enumGet || !key.enumValues) break;
                    std::array<const char*, 8> items{};
                    const int count =
                        std::min<int>(key.enumCount,
                                      static_cast<int>(items.size()));
                    const int current = key.enumGet(cfg);
                    int selected = 0;
                    for (int i = 0; i < count; ++i) {
                        items[static_cast<std::size_t>(i)] =
                            chinese ? key.enumValues[i].labelZh
                                    : key.enumValues[i].labelEn;
                        if (key.enumValues[i].value == current) selected = i;
                    }
                    const bool open =
                        uiBeginSelect(id.c_str(), items[selected], controlW,
                                      rowStyle);
                    controlHovered = ImGui::IsItemHovered();
                    if (open) {
                        for (int i = 0; i < count; ++i) {
                            ImGui::PushID(i);
                            const bool isSelected = i == selected;
                            if (isSelected) {
                                ImGui::PushStyleColor(ImGuiCol_Text,
                                                      rowStyle.palette.accent);
                            }
                            if (ImGui::Selectable(
                                    items[static_cast<std::size_t>(i)],
                                    isSelected)) {
                                key.enumSet(
                                    cfg,
                                    key.enumValues[i].value);
                                changed = true;
                                ImGui::CloseCurrentPopup();
                            }
                            if (isSelected) ImGui::PopStyleColor();
                            ImGui::PopID();
                        }
                    }
                    uiEndSelect(open);
                    break;
                }
                case SettingsWidget::Input: {
                    std::array<char, 512>& value = buffer(key);
                    ImGui::SetNextItemWidth(controlW);
                    ImGui::InputText(id.c_str(), value.data(), value.size());
                    changed = ImGui::IsItemDeactivatedAfterEdit();
                    controlHovered = ImGui::IsItemHovered();
                    break;
                }
                case SettingsWidget::Hotkey: {
                    std::array<char, 512>& value = buffer(key);
                    changed =
                        hotkeyRow(key, value, chinese, controlW,
                                  &controlHovered) ||
                        changed;
                    break;
                }
                case SettingsWidget::FontPicker: {
                    if (std::string* fontPath = configStringField(cfg, key)) {
                        const bool uiFont =
                            std::string_view(key.section) == "ui_font";
                        changed = fontCombo(fontPath, id, uiFont, chinese,
                                            controlW, &controlHovered) ||
                                  changed;
                    }
                    break;
                }
                case SettingsWidget::ThemePicker: {
                    changed = themeCombo(cfg, chinese, controlW,
                                         &controlHovered) ||
                              changed;
                    break;
                }
                case SettingsWidget::ThemeFileInfo: {
                    const std::string name =
                        std::filesystem::path(cfg.themeFile)
                            .filename()
                            .string();
                    ImGui::PushFont(style.fonts.small, style.fonts.smallSize);
                    ImGui::PushStyleColor(ImGuiCol_Text,
                                          style.palette.textDim);
                    ImGui::TextUnformatted(name.c_str());
                    ImGui::PopStyleColor();
                    ImGui::PopFont();
                    controlHovered = ImGui::IsItemHovered();
                    break;
                }
                case SettingsWidget::Checkbox:
                case SettingsWidget::None:
                    break;
            }
            if (!enabled) ImGui::EndDisabled();
            if (tooltip && (controlHovered || rowHovered) &&
                ImGui::IsWindowHovered()) {
                uiTooltip(tooltip);
            }
        } else if (tooltip && rowHovered) {
            uiTooltip(tooltip);
        }

        if (!last) {
            ImGui::GetWindowDrawList()->AddLine(
                ImVec2(rowPos.x + 2.0f, rowPos.y + rowH),
                ImVec2(rowPos.x + avail - 2.0f, rowPos.y + rowH),
                uiU32(style.palette.separator), 1.0f);
        }
        // Close the row with a Dummy() of its full height plus the separator,
        // so the card's cursor moves by exactly what rowAdvance() budgeted:
        // ImGui adds ItemSpacing.y after the dummy as well. Going back to the
        // row start first avoids SetCursorScreenPos() pushing past the known
        // content boundary.
        ImGui::SetCursorScreenPos(rowPos);
        ImGui::Dummy(ImVec2(avail, rowH + (last ? 0.0f : 1.0f)));
        return changed;
    }

    // Height a row adds to its card: the row, the separator under it and the
    // ItemSpacing.y ImGui appends to the closing Dummy(). The last row's
    // spacing lands past the content edge, so it is not part of the card.
    float rowAdvance(const RowMetrics& metrics, bool last) const {
        if (last) return metrics.rowH;
        return metrics.rowH + 1.0f + ImGui::GetStyle().ItemSpacing.y;
    }

    // `trailing` is the height of content drawn after the rows (the theme
    // swatches). Such rows all get a separator and spacing underneath, which
    // is also how drawTab() submits them.
    float cardHeightForRows(const std::vector<const ConfigKey*>& rows,
                            bool chinese, float trailing) const {
        // Measure at the width the rows are drawn at. Once the body scrollbar
        // is up, GetContentRegionAvail() has already lost its width; before it
        // is up the width is reserved anyway, so a label measured on the
        // first frame may wrap early but never late.
        const ImVec2 frame = uiCardFrame();
        const float bodyW = ImGui::GetContentRegionAvail().x;
        const float scrollbar = ImGui::GetScrollMaxY() > 0.0f
                                    ? 0.0f
                                    : ImGui::GetStyle().ScrollbarSize;
        const float rowAvail =
            std::max(160.0f, bodyW - frame.x - scrollbar);
        float height = trailing + frame.y;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            height += rowAdvance(measureRow(*rows[i], chinese, rowAvail),
                                 i + 1 == rows.size() && trailing <= 0.0f);
        }
        return height;
    }

    void drawUpdatePanel(bool chinese) {
        const UpdateUiState& state = updateState;
        const std::string& errorText =
            chinese && !state.error.zh.empty() ? state.error.zh : state.error.en;
        const ImVec2 frame = uiCardFrame();
        const float bodyW = ImGui::GetContentRegionAvail().x;
        const float scrollbar = ImGui::GetScrollMaxY() > 0.0f
                                    ? 0.0f
                                    : ImGui::GetStyle().ScrollbarSize;
        const float wrapW = std::max(160.0f, bodyW - frame.x - scrollbar);
        const float bodySize = style.fonts.bodySize;
        const float smallSize = style.fonts.smallSize;
        const float monoSize = style.fonts.monoSize;
        const float rowH = std::max(bodySize, monoSize) + 16.0f;
        const float buttonH = 32.0f;

        const bool busy = state.checking ||
                          state.phase == UpdatePhase::Downloading ||
                          state.phase == UpdatePhase::Verifying ||
                          state.phase == UpdatePhase::Installing;
        std::string statusText;
        ImVec4 statusColor = style.palette.textDim;
        if (state.checking) {
            statusText = settingsUiText(SettingsUiText::UpdateChecking, chinese);
            statusColor = style.palette.accent;
        } else {
            switch (state.phase) {
                case UpdatePhase::Idle:
                    statusText =
                        settingsUiText(SettingsUiText::UpdateIdle, chinese);
                    break;
                case UpdatePhase::UpToDate:
                    statusText =
                        settingsUiText(SettingsUiText::UpdateUpToDate, chinese);
                    statusColor = style.palette.accent;
                    break;
                case UpdatePhase::Available:
                    statusText =
                        std::string(settingsUiText(
                            SettingsUiText::UpdateAvailablePrefix, chinese)) +
                        state.latestVersion;
                    statusColor = style.palette.accent;
                    break;
                case UpdatePhase::CheckFailed:
                    statusText =
                        std::string(settingsUiText(
                            SettingsUiText::UpdateCheckFailedPrefix, chinese)) +
                        errorText;
                    statusColor = style.palette.danger;
                    break;
                case UpdatePhase::Downloading:
                    statusText = settingsUiText(SettingsUiText::UpdateDownloading,
                                                chinese);
                    statusColor = style.palette.accent;
                    if (state.downloadTotal > 0) {
                        const long long percent = std::clamp<long long>(
                            state.downloadReceived * 100 /
                                state.downloadTotal,
                            0, 100);
                        statusText += " " + std::to_string(percent) + "%";
                    }
                    break;
                case UpdatePhase::Verifying:
                    statusText =
                        settingsUiText(SettingsUiText::UpdateVerifying, chinese);
                    statusColor = style.palette.accent;
                    break;
                case UpdatePhase::Installing:
                    statusText =
                        settingsUiText(SettingsUiText::UpdateInstalling, chinese);
                    statusColor = style.palette.accent;
                    break;
                case UpdatePhase::InstallFailed:
                    statusText =
                        std::string(settingsUiText(
                            SettingsUiText::InstallFailedPrefix, chinese)) +
                        errorText;
                    statusColor = style.palette.danger;
                    break;
            }
        }

        const std::string notesText =
            (state.phase == UpdatePhase::Idle ||
             state.phase == UpdatePhase::UpToDate || state.notes.empty())
                ? std::string()
                : truncateUtf8(state.notes, 1200);
        const std::string blockedText =
            (state.phase == UpdatePhase::Available &&
             state.installUi == UpdateInstallUi::Blocked)
                ? [&] {
                      const UpdateBilingualText& reason =
                          state.installBlockedReason;
                      const char* localized = chinese ? reason.zh : reason.en;
                      if (localized && *localized) return std::string(localized);
                      const UpdateBilingualText& fallback =
                          kUpdateReasonBlockedFallback;
                      return std::string(chinese ? fallback.zh : fallback.en);
                  }()
                : std::string();
        const std::string manualText =
            (state.phase == UpdatePhase::InstallFailed &&
             !state.installCommand.empty())
                ? std::string(settingsUiText(
                      SettingsUiText::UpdateManualCommand, chinese)) +
                      state.installCommand
                : std::string();
        const std::string failureText =
            (!errorText.empty() && state.phase != UpdatePhase::CheckFailed &&
             state.phase != UpdatePhase::InstallFailed)
                ? std::string(settingsUiText(
                      SettingsUiText::UpdateCheckFailedPrefix, chinese)) +
                      errorText
                : std::string();
        const std::string pageErrorText =
            state.pageOpenFailed
                ? std::string(chinese ? kUpdateErrorOpenPage.zh
                                      : kUpdateErrorOpenPage.en)
                : std::string();
        const bool showPage = !state.pageUrl.empty();
        const bool showInstall = state.phase == UpdatePhase::Available &&
                                 state.installUi == UpdateInstallUi::Available;
        const bool showProgress = state.phase == UpdatePhase::Downloading;

        auto textHeight = [](ImFont* font, float size, const std::string& text,
                             float width) {
            if (text.empty()) return 0.0f;
            return font->CalcTextSizeA(size, FLT_MAX, width, text.c_str()).y;
        };
        const float statusH =
            textHeight(style.fonts.body, bodySize, statusText, wrapW);
        const float notesH =
            textHeight(style.fonts.body, bodySize, notesText, wrapW);
        const float blockedH =
            textHeight(style.fonts.small, smallSize, blockedText, wrapW);
        const float manualH =
            textHeight(style.fonts.small, smallSize, manualText, wrapW);
        const float failureH =
            textHeight(style.fonts.body, bodySize, failureText, wrapW);
        const float pageErrorH =
            textHeight(style.fonts.body, bodySize, pageErrorText, wrapW);
        float contentH = rowH * 2.0f + statusH + 8.0f;
        if (showProgress) contentH += 8.0f + 12.0f;
        if (!failureText.empty()) contentH += failureH + 8.0f;
        if (!pageErrorText.empty()) contentH += pageErrorH + 8.0f;
        if (!notesText.empty()) {
            contentH += smallSize + 6.0f + notesH + 10.0f;
        }
        if (!blockedText.empty()) contentH += blockedH + 8.0f;
        if (!manualText.empty()) contentH += manualH + 8.0f;
        contentH += buttonH + 10.0f;

        uiSectionLabel(style, settingsUiText(SettingsUiText::UpdateSection,
                                             chinese));
        uiCardBegin(style, "##update.status", frame.y + contentH);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        float y = origin.y;

        auto drawInfoRow = [&](const char* label, const std::string& value) {
            draw->AddText(style.fonts.body, bodySize,
                          ImVec2(origin.x, y + (rowH - bodySize) * 0.5f - 1.0f),
                          uiU32(style.palette.textDim), label);
            const float valueW = style.fonts.mono->CalcTextSizeA(
                monoSize, FLT_MAX, 0.0f, value.c_str()).x;
            draw->AddText(
                style.fonts.mono, monoSize,
                ImVec2(origin.x + wrapW - valueW,
                       y + (rowH - monoSize) * 0.5f - 1.0f),
                uiU32(style.palette.text), value.c_str());
            y += rowH;
        };
        drawInfoRow(settingsUiText(SettingsUiText::UpdateCurrentVersion,
                                   chinese),
                    state.currentVersion);
        const std::string lastChecked =
            state.hasLastChecked && state.lastCheckedMs > 0
                ? formatUpdateCheckedTime(state.lastCheckedMs)
                : std::string(settingsUiText(SettingsUiText::UpdateNeverChecked,
                                             chinese));
        drawInfoRow(settingsUiText(SettingsUiText::UpdateLastChecked, chinese),
                    lastChecked);

        if (!statusText.empty()) {
            draw->AddText(style.fonts.body, bodySize, ImVec2(origin.x, y),
                          uiU32(statusColor), statusText.c_str(), nullptr,
                          wrapW);
        }
        y += statusH + 8.0f;

        if (!failureText.empty()) {
            draw->AddText(style.fonts.body, bodySize, ImVec2(origin.x, y),
                          uiU32(style.palette.danger), failureText.c_str(),
                          nullptr, wrapW);
            y += failureH + 8.0f;
        }
        if (!pageErrorText.empty()) {
            draw->AddText(style.fonts.body, bodySize, ImVec2(origin.x, y),
                          uiU32(style.palette.danger), pageErrorText.c_str(),
                          nullptr, wrapW);
            y += pageErrorH + 8.0f;
        }

        if (showProgress) {
            const float fraction =
                state.downloadTotal > 0
                    ? std::clamp(static_cast<float>(state.downloadReceived) /
                                     static_cast<float>(state.downloadTotal),
                                 0.0f, 1.0f)
                    : 0.0f;
            draw->AddRectFilled(ImVec2(origin.x, y),
                                ImVec2(origin.x + wrapW, y + 8.0f),
                                uiU32(style.palette.fieldBg), 4.0f);
            if (fraction > 0.0f) {
                draw->AddRectFilled(
                    ImVec2(origin.x, y),
                    ImVec2(origin.x + wrapW * fraction, y + 8.0f),
                    uiU32(style.palette.accent), 4.0f);
            }
            y += 8.0f + 12.0f;
        }

        if (!notesText.empty()) {
            draw->AddText(style.fonts.small, smallSize, ImVec2(origin.x, y),
                          uiU32(style.palette.textFaint),
                          settingsUiText(SettingsUiText::UpdateNotes, chinese));
            y += smallSize + 6.0f;
            draw->AddText(style.fonts.body, bodySize, ImVec2(origin.x, y),
                          uiU32(style.palette.textDim), notesText.c_str(),
                          nullptr, wrapW);
            y += notesH + 10.0f;
        }
        if (!blockedText.empty()) {
            draw->AddText(style.fonts.small, smallSize, ImVec2(origin.x, y),
                          uiU32(style.palette.textDim), blockedText.c_str(),
                          nullptr, wrapW);
            y += blockedH + 8.0f;
        }
        if (!manualText.empty()) {
            draw->AddText(style.fonts.small, smallSize, ImVec2(origin.x, y),
                          uiU32(style.palette.textDim), manualText.c_str(),
                          nullptr, wrapW);
            y += manualH + 8.0f;
        }

        ImGui::SetCursorScreenPos(ImVec2(origin.x, y + 2.0f));
        ImGui::PushFont(style.fonts.body, bodySize);
        auto buttonWidth = [&](const char* label) {
            return std::max(
                110.0f,
                style.fonts.body->CalcTextSizeA(bodySize, FLT_MAX, 0.0f, label)
                        .x +
                    32.0f);
        };
        bool first = true;
        auto place = [&] {
            if (!first) ImGui::SameLine(0.0f, 10.0f);
            first = false;
        };
        {
            place();
            const char* label =
                settingsUiText(SettingsUiText::UpdateCheckNow, chinese);
            ImGui::BeginDisabled(busy);
            if (uiPrimaryButton(label, style, buttonWidth(label), buttonH)) {
                pendingUpdateAction = UpdateAction::Check;
            }
            ImGui::EndDisabled();
        }
        if (showPage) {
            place();
            const char* label =
                settingsUiText(SettingsUiText::UpdateOpenPage, chinese);
            if (uiPrimaryButton(label, style, buttonWidth(label), buttonH)) {
                pendingUpdateAction = UpdateAction::OpenPage;
            }
        }
        if (showInstall) {
            place();
            const char* label =
                settingsUiText(SettingsUiText::UpdateDownloadInstall, chinese);
            if (uiPrimaryButton(label, style, buttonWidth(label), buttonH)) {
                pendingUpdateAction = UpdateAction::DownloadInstall;
            }
        }
        ImGui::PopFont();
        uiCardEnd();
    }

    void drawShellIntegrationPanel(bool chinese) {
        const ShellIntegrationState& state = shellIntegrationState;
        const ImVec2 frame = uiCardFrame();
        const float bodyW = ImGui::GetContentRegionAvail().x;
        const float scrollbar = ImGui::GetScrollMaxY() > 0.0f
                                    ? 0.0f
                                    : ImGui::GetStyle().ScrollbarSize;
        const float wrapW = std::max(160.0f, bodyW - frame.x - scrollbar);
        const float bodySize = style.fonts.bodySize;
        const float smallSize = style.fonts.smallSize;
        const float monoSize = style.fonts.monoSize;
        const float rowH = std::max(bodySize, monoSize) + 16.0f;
        const float buttonH = 32.0f;

        const std::string shellText =
            state.shell.empty() ? std::string("/bin/sh") : state.shell;
        const std::string startupText =
            state.rcPath.empty() ? std::string("-") : state.rcPath;
        const bool ready =
            state.supported && state.blocker == ShellIntegrationBlocker::None;
        std::string statusText;
        ImVec4 statusColor = style.palette.textDim;
        if (!state.supported) {
            statusText =
                settingsUiText(SettingsUiText::ShellIntegrationUnsupported,
                               chinese);
            statusColor = style.palette.warning;
        } else if (state.blocker != ShellIntegrationBlocker::None) {
            statusColor = style.palette.warning;
            switch (state.blocker) {
                case ShellIntegrationBlocker::MissingHome:
                    statusText = settingsUiText(
                        SettingsUiText::ShellIntegrationMissingHome, chinese);
                    break;
                case ShellIntegrationBlocker::RelativeZdotdir:
                    statusText = settingsUiText(
                        SettingsUiText::ShellIntegrationRelativeZdotdir,
                        chinese);
                    break;
                case ShellIntegrationBlocker::MissingConfigDir:
                    statusText = settingsUiText(
                        SettingsUiText::ShellIntegrationMissingConfigDir,
                        chinese);
                    break;
                case ShellIntegrationBlocker::UnsupportedShell:
                case ShellIntegrationBlocker::None:
                    break;
            }
        } else if (state.installed) {
            statusText = settingsUiText(
                SettingsUiText::ShellIntegrationInstalled, chinese);
            statusColor = style.palette.accent;
        } else {
            statusText = settingsUiText(
                SettingsUiText::ShellIntegrationNotInstalled, chinese);
        }
        const std::string errorText =
            state.error.empty()
                ? std::string()
                : std::string(settingsUiText(
                      SettingsUiText::InstallFailedPrefix, chinese)) +
                      state.error;
        const char* hintText =
            ready ? settingsUiText(SettingsUiText::ShellIntegrationHint, chinese)
                  : nullptr;

        auto textHeight = [](ImFont* font, float size, const std::string& text,
                             float width) {
            if (text.empty()) return 0.0f;
            return font->CalcTextSizeA(size, FLT_MAX, width, text.c_str()).y;
        };
        const float statusH =
            textHeight(style.fonts.body, bodySize, statusText, wrapW);
        const float errorH =
            textHeight(style.fonts.body, bodySize, errorText, wrapW);
        const float hintH = hintText
                                ? textHeight(style.fonts.small, smallSize,
                                             hintText, wrapW)
                                : 0.0f;
        float contentH = rowH * 2.0f + statusH + 8.0f;
        if (!errorText.empty()) contentH += errorH + 8.0f;
        if (hintText) contentH += hintH + 8.0f;
        if (ready) contentH += buttonH + 10.0f;

        uiSectionLabel(
            style,
            settingsUiText(SettingsUiText::ShellIntegrationSection, chinese));
        uiCardBegin(style, "##shell.integration", frame.y + contentH);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        float y = origin.y;

        auto drawInfoRow = [&](const char* label, const std::string& value,
                               bool monospace) {
            draw->AddText(style.fonts.body, bodySize,
                          ImVec2(origin.x, y + (rowH - bodySize) * 0.5f - 1.0f),
                          uiU32(style.palette.textDim), label);
            const float labelW = style.fonts.body->CalcTextSizeA(
                bodySize, FLT_MAX, 0.0f, label).x;
            const float valueMax = std::max(40.0f, wrapW - labelW - 16.0f);
            ImFont* valueFont = monospace ? style.fonts.mono : style.fonts.body;
            const float valueSize = monospace ? monoSize : bodySize;
            ImGui::PushFont(valueFont, valueSize);
            const std::string shown = uiEllipsize(value.c_str(), valueMax);
            ImGui::PopFont();
            const float valueW = valueFont->CalcTextSizeA(
                valueSize, FLT_MAX, 0.0f, shown.c_str()).x;
            draw->AddText(valueFont, valueSize,
                          ImVec2(origin.x + wrapW - valueW,
                                 y + (rowH - valueSize) * 0.5f - 1.0f),
                          uiU32(style.palette.text), shown.c_str());
            if (ImGui::IsWindowHovered() &&
                ImGui::IsMouseHoveringRect(
                    ImVec2(origin.x, y), ImVec2(origin.x + wrapW, y + rowH))) {
                uiTooltip(value.c_str());
            }
            y += rowH;
        };
        drawInfoRow(settingsUiText(SettingsUiText::ShellIntegrationShell, chinese),
                    shellText, true);
        drawInfoRow(
            settingsUiText(SettingsUiText::ShellIntegrationStartupFile, chinese),
            startupText, true);

        if (!statusText.empty()) {
            draw->AddText(style.fonts.body, bodySize, ImVec2(origin.x, y),
                          uiU32(statusColor), statusText.c_str(), nullptr,
                          wrapW);
        }
        y += statusH + 8.0f;

        if (!errorText.empty()) {
            draw->AddText(style.fonts.body, bodySize, ImVec2(origin.x, y),
                          uiU32(style.palette.danger), errorText.c_str(),
                          nullptr, wrapW);
            y += errorH + 8.0f;
        }
        if (hintText && *hintText) {
            draw->AddText(style.fonts.small, smallSize, ImVec2(origin.x, y),
                          uiU32(style.palette.textFaint), hintText, nullptr,
                          wrapW);
            y += hintH + 8.0f;
        }

        if (ready) {
            ImGui::SetCursorScreenPos(ImVec2(origin.x, y + 2.0f));
            ImGui::PushFont(style.fonts.body, bodySize);
            const char* label = settingsUiText(
                state.installed ? SettingsUiText::ShellIntegrationReinstall
                                : SettingsUiText::ShellIntegrationInstall,
                chinese);
            const float labelW = style.fonts.body->CalcTextSizeA(
                bodySize, FLT_MAX, 0.0f, label).x;
            const float buttonW = std::max(110.0f, labelW + 32.0f);
            if (uiPrimaryButton(label, style, buttonW, buttonH)) {
                pendingShellIntegrationAction = ShellIntegrationAction::Install;
            }
            ImGui::PopFont();
        }
        uiCardEnd();
    }

    bool drawTab(Config& cfg, SettingsTab tab, bool chinese) {
        bool changed = false;
        if (tab == SettingsTab::Update) drawUpdatePanel(chinese);
        if (tab == SettingsTab::Terminal) drawShellIntegrationPanel(chinese);
        std::vector<SettingsGroup> groups;
        for (const ConfigKey* key : settingsKeys(tab)) {
            if (key->widget == SettingsWidget::ThemeFileInfo &&
                cfg.themeFile.empty()) {
                continue;
            }
            if (std::find(groups.begin(), groups.end(), key->group) ==
                groups.end()) {
                groups.push_back(key->group);
            }
        }

        for (SettingsGroup group : groups) {
            std::vector<const ConfigKey*> rows;
            for (const ConfigKey* key : settingsKeys(tab)) {
                if (key->group != group) continue;
                if (key->widget == SettingsWidget::ThemeFileInfo &&
                    cfg.themeFile.empty()) {
                    continue;
                }
                rows.push_back(key);
            }
            if (rows.empty()) continue;

            if (const char* label = settingsGroupLabel(group, chinese)) {
                uiSectionLabel(style, label);
            }
            ImGui::PushID(static_cast<int>(std::to_underlying(tab)) * 100 +
                          static_cast<int>(std::to_underlying(group)));
            const bool extraSwatches =
                tab == SettingsTab::Appearance && group == SettingsGroup::Theme;
            const float cardH = cardHeightForRows(
                rows, chinese, extraSwatches ? 34.0f : 0.0f);
            uiCardBegin(style, "##card", cardH);
            for (std::size_t i = 0; i < rows.size(); ++i) {
                const bool last =
                    (i + 1 == rows.size()) && !extraSwatches;
                changed = drawRow(cfg, *rows[i], chinese, last) || changed;
            }
            if (extraSwatches) drawThemeSwatches(cfg.theme);
            uiCardEnd();
            ImGui::PopID();
        }
        return changed;
    }

    bool drawSearchResults(Config& cfg, bool chinese,
                           const std::vector<SearchHit>& hits) {
        if (hits.empty()) {
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float avail = ImGui::GetContentRegionAvail().x;
            const float cx = start.x + avail * 0.5f;
            ImDrawList* draw = ImGui::GetWindowDrawList();
            uiDrawIcon(draw, UiIcon::Search,
                       ImVec2(cx, start.y + 84.0f), 30.0f,
                       uiU32(style.palette.textFaint), 1.4f);
            const char* title =
                settingsUiText(SettingsUiText::NoMatchingSettings, chinese);
            const char* hint =
                settingsUiText(SettingsUiText::SearchHint, chinese);
            const float titleW =
                style.fonts.body
                    ->CalcTextSizeA(style.fonts.bodySize, FLT_MAX, 0.0f, title)
                    .x;
            const float hintW =
                style.fonts.small
                    ->CalcTextSizeA(style.fonts.smallSize, FLT_MAX, 0.0f, hint)
                    .x;
            draw->AddText(style.fonts.body, style.fonts.bodySize,
                          ImVec2(cx - titleW * 0.5f, start.y + 112.0f),
                          uiU32(style.palette.textDim), title);
            draw->AddText(style.fonts.small, style.fonts.smallSize,
                          ImVec2(cx - hintW * 0.5f, start.y + 136.0f),
                          uiU32(style.palette.textFaint), hint);
            ImGui::Dummy(ImVec2(avail, 180.0f));
            return false;
        }

        bool changed = false;
        for (std::size_t i = 0; i < hits.size();) {
            const SettingsTab tab = hits[i].tab;
            std::vector<const ConfigKey*> rows;
            while (i < hits.size() && hits[i].tab == tab) {
                rows.push_back(hits[i].key);
                ++i;
            }
            uiSectionLabel(style, settingsTabTitle(tab, chinese));
            ImGui::PushID(static_cast<int>(std::to_underlying(tab)));
            uiCardBegin(style, "##search.card",
                        cardHeightForRows(rows, chinese, 0.0f));
            for (std::size_t j = 0; j < rows.size(); ++j) {
                changed = drawRow(cfg, *rows[j], chinese,
                                  j + 1 == rows.size()) ||
                          changed;
            }
            uiCardEnd();
            ImGui::PopID();
        }
        return changed;
    }

    void drawSidebar(Config& cfg, bool chinese,
                     const std::string& configPath) {
        (void)cfg;
        const ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 win = ImGui::GetWindowSize();
        const bool rail = win.x < 780.0f;
        const float width = rail ? kRailWidth : kSidebarWidth;
        ImDrawList* draw = ImGui::GetWindowDrawList();

        draw->AddRectFilled(
            pos, ImVec2(pos.x + width, pos.y + win.y),
            uiU32(style.palette.sidebarBg),
            static_cast<float>(SettingsWindow::kCornerRadius),
            ImDrawFlags_RoundCornersLeft);
        draw->AddLine(ImVec2(pos.x + width - 0.5f, pos.y + 1.0f),
                      ImVec2(pos.x + width - 0.5f, pos.y + win.y - 1.0f),
                      uiU32(style.palette.separator), 1.0f);

        const float pad = rail ? 12.0f : 18.0f;
        float y = pos.y + 18.0f;
        if (rail) {
            const ImVec2 tileMin(pos.x + pad, y);
            const ImVec2 tileMax(tileMin.x + 44.0f, tileMin.y + 44.0f);
            draw->AddRectFilled(tileMin, tileMax,
                                uiU32(style.palette.accentSoft), 11.0f);
            const char* mark = "P";
            const float mw =
                style.fonts.title
                    ->CalcTextSizeA(style.fonts.titleSize, FLT_MAX, 0.0f, mark)
                    .x;
            draw->AddText(style.fonts.title, style.fonts.titleSize,
                          ImVec2((tileMin.x + tileMax.x - mw) * 0.5f,
                                 (tileMin.y + tileMax.y -
                                  style.fonts.titleSize) *
                                     0.5f - 2.0f),
                          uiU32(style.palette.accent), mark);
            y += 58.0f;
        } else {
            draw->AddCircleFilled(ImVec2(pos.x + pad + 3.0f, y + 6.0f), 3.0f,
                                  uiU32(style.palette.accent));
            draw->AddText(style.fonts.small, style.fonts.smallSize,
                          ImVec2(pos.x + pad + 12.0f, y - 2.0f),
                          uiU32(style.palette.textDim), "popterm");
            const char* title =
                settingsUiText(SettingsUiText::Settings, chinese);
            draw->AddText(style.fonts.title, style.fonts.titleSize,
                          ImVec2(pos.x + pad, y + 16.0f),
                          uiU32(style.palette.text), title);
            y += std::max(52.0f, style.fonts.titleSize + 29.0f);

            // Search field: one painted rounded surface with a transparent
            // InputText on top. The input shrinks by the clear button's width
            // so the cross never overlaps it (an overlapping item would only
            // become hoverable one frame after it was hovered, swallowing the
            // first click).
            const float fieldX = pos.x + pad;
            const float fieldW = width - pad * 2.0f;
            const bool hasQuery = search[0] != '\0';
            const float fieldH =
                std::max(27.0f, style.fonts.bodySize + 10.0f);
            const ImVec2 fieldPos(fieldX, y);
            const ImVec2 fieldMax(fieldX + fieldW, y + fieldH);
            const bool fieldHovered =
                ImGui::IsMouseHoveringRect(fieldPos, fieldMax);
            draw->AddRectFilled(fieldPos, fieldMax,
                                uiU32(fieldHovered ? style.palette.fieldHover
                                                   : style.palette.fieldBg),
                                9.0f);
            draw->AddRect(fieldPos, fieldMax,
                          uiU32(style.palette.fieldBorder), 9.0f, 0, 1.0f);

            ImGui::SetCursorScreenPos(fieldPos);
            ImGui::SetNextItemWidth(fieldW - (hasQuery ? 26.0f : 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                                ImVec2(28.0f, 6.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, kTransparentField);
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, kTransparentField);
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, kTransparentField);
            ImGui::PushStyleColor(ImGuiCol_Border, kTransparentField);
            ImGui::PushStyleColor(ImGuiCol_NavCursor, kTransparentField);
            if (ImGui::InputTextWithHint(
                    "##settings.search",
                    settingsUiText(SettingsUiText::SearchPlaceholder, chinese),
                    search.data(), search.size())) {
                pendingScrollReset = true;
            }
            ImGui::PopStyleColor(5);
            ImGui::PopStyleVar(2);
            const bool focused =
                ImGui::IsItemActive() || ImGui::IsItemFocused();
            uiDrawIcon(draw, UiIcon::Search,
                       ImVec2(fieldPos.x + 14.0f, fieldPos.y + fieldH * 0.5f),
                       13.0f,
                       uiU32(focused ? style.palette.accent
                                     : style.palette.textFaint),
                       1.4f);
            if (focused) {
                draw->AddRect(fieldPos, fieldMax,
                              uiU32(uiWithAlpha(style.palette.accent, 0.75f)),
                              9.0f, 0, 1.5f);
            }
            if (hasQuery) {
                if (uiIconButton("##search.clear", UiIcon::Close,
                                 ImVec2(fieldMax.x - 24.0f,
                                        fieldPos.y + 2.0f),
                                 22.0f, style)) {
                    search[0] = '\0';
                    pendingScrollReset = true;
                }
            }
            y += fieldH + 15.0f;
        }

        // While a search is showing, no page is displayed, so no sidebar item
        // is marked as selected; clicking one clears the query.
        const bool searching = search[0] != '\0';
        const int selected =
            searching ? -1 : static_cast<int>(std::to_underlying(activeTab));
        const float navStart = y + (rail ? 0.0f : 6.0f);
        if (!searching) {
            const float pillTarget =
                navStart + static_cast<float>(selected - 1) *
                               (kNavItemHeight + kNavGap);
            const float pillY =
                uiTween(ImGui::GetID("##settings.navpill"), pillTarget, 18.0f);
            draw->AddRectFilled(
                ImVec2(pos.x + 12.0f, pillY),
                ImVec2(pos.x + width - 12.0f, pillY + kNavItemHeight),
                uiU32(style.palette.accentSoft), 9.0f);
            if (!rail) {
                draw->AddRectFilled(
                    ImVec2(pos.x + 12.0f, pillY + 9.0f),
                    ImVec2(pos.x + 15.0f,
                           pillY + kNavItemHeight - 9.0f),
                    uiU32(style.palette.accent), 1.5f);
            }
        }

        for (int i = 1; i < std::to_underlying(SettingsTab::Count); ++i) {
            const auto tab = static_cast<SettingsTab>(i);
            const float itemY = navStart + static_cast<float>(i - 1) *
                                             (kNavItemHeight + kNavGap);
            ImGui::SetCursorScreenPos(ImVec2(pos.x + 12.0f, itemY));
            ImGui::PushID(i);
            ImGui::InvisibleButton("##nav",
                                   ImVec2(width - 24.0f, kNavItemHeight));
            const bool hovered = ImGui::IsItemHovered();
            const bool pressed = ImGui::IsItemClicked();
            const bool focused = ImGui::IsItemFocused();
            ImGui::PopID();
            if (pressed) {
                activeTab = tab;
                search[0] = '\0';
                pendingScrollReset = true;
            }
            if (hovered && i != selected) {
                draw->AddRectFilled(
                    ImVec2(pos.x + 12.0f, itemY),
                    ImVec2(pos.x + width - 12.0f, itemY + kNavItemHeight),
                    uiU32(style.palette.rowHover), 9.0f);
            }
            if (focused && !hovered) {
                draw->AddRect(
                    ImVec2(pos.x + 12.0f, itemY),
                    ImVec2(pos.x + width - 12.0f, itemY + kNavItemHeight),
                    uiU32(uiWithAlpha(style.palette.accent, 0.6f)), 9.0f, 0,
                    1.5f);
            }
            const ImU32 iconColor =
                i == selected ? uiU32(style.palette.accent)
                              : uiU32(style.palette.textDim);
            const ImVec2 iconCenter =
                rail ? ImVec2(pos.x + width * 0.5f,
                              itemY + kNavItemHeight * 0.5f)
                     : ImVec2(pos.x + 30.0f, itemY + kNavItemHeight * 0.5f);
            uiDrawIcon(draw, tabIcon(tab), iconCenter, 18.0f, iconColor, 1.5f);
            if (!rail) {
                draw->AddText(
                    style.fonts.body, style.fonts.bodySize,
                    ImVec2(pos.x + 48.0f,
                           itemY + (kNavItemHeight - style.fonts.bodySize) *
                                       0.5f - 1.0f),
                    i == selected ? uiU32(style.palette.text)
                                  : uiU32(style.palette.textDim),
                    settingsTabTitle(tab, chinese));
            } else if (hovered &&
                       ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                uiTooltip(settingsTabTitle(tab, chinese));
            }
        }

        if (!rail && configPath.size() > 0 && win.y > 430.0f) {
            const float bottom = pos.y + win.y - 16.0f;
            ImGui::PushFont(style.fonts.small, style.fonts.smallSize);
            const std::string full = configPath;
            const std::filesystem::path path(full);
            std::string name = path.filename().string();
            if (name.empty()) name = full;
            const std::string dir = path.parent_path().string();
            const float textW = width - pad * 2.0f - 4.0f;
            const std::string label =
                settingsUiText(SettingsUiText::ConfigFile, chinese);
            draw->AddText(style.fonts.small, style.fonts.smallSize,
                          ImVec2(pos.x + pad, bottom - 42.0f),
                          uiU32(style.palette.textFaint), label.c_str());
            const std::string shortName = uiEllipsize(name.c_str(), textW);
            draw->AddText(style.fonts.small, style.fonts.smallSize,
                          ImVec2(pos.x + pad, bottom - 26.0f),
                          uiU32(style.palette.textDim), shortName.c_str());
            if (!dir.empty()) {
                const std::string shortDir = uiEllipsize(dir.c_str(), textW);
                draw->AddText(style.fonts.small, style.fonts.smallSize,
                              ImVec2(pos.x + pad, bottom - 11.0f),
                              uiU32(style.palette.textFaint),
                              shortDir.c_str());
            }
            ImGui::PopFont();
            if (ImGui::IsWindowHovered() &&
                ImGui::IsMouseHoveringRect(
                    ImVec2(pos.x + pad, bottom - 44.0f),
                    ImVec2(pos.x + width - pad, bottom))) {
                uiTooltip(full.c_str());
            }
        }
    }

    void drawFooter(const std::string&, bool chinese, FrameResult* result) {
        const ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 win = ImGui::GetWindowSize();
        const float rail = win.x < 780.0f ? kRailWidth : kSidebarWidth;
        const float padX = win.x - rail < 560.0f ? 22.0f : 30.0f;
        const float contentX = pos.x + rail;
        const float footerH = footerHeight();
        const float footerTop = pos.y + win.y - footerH;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddLine(ImVec2(contentX + padX, footerTop),
                      ImVec2(pos.x + win.x - padX, footerTop),
                      uiU32(style.palette.separator), 1.0f);

        const float btnW = 88.0f;
        const float btnH = std::max(30.0f, style.fonts.bodySize + 13.0f);
        const float buttonX = pos.x + win.x - padX - btnW;
        const float centerY = footerTop + footerH * 0.5f;

        ImGui::PushFont(style.fonts.body, style.fonts.bodySize);
        ImGui::SetCursorScreenPos(
            ImVec2(buttonX, centerY - btnH * 0.5f));
        if (uiPrimaryButton(settingsUiText(SettingsUiText::Done, chinese),
                            style, btnW, btnH)) {
            result->close = true;
        }
        ImGui::PopFont();

        const float left = contentX + padX;
        const float maxW = buttonX - 16.0f - left;
        if (!status.empty()) {
            draw->AddCircleFilled(ImVec2(left + 4.0f, centerY), 3.5f,
                                  uiU32(style.palette.danger));
            ImGui::PushFont(style.fonts.small, style.fonts.smallSize);
            const std::string text = uiEllipsize(status.c_str(), maxW - 14.0f);
            draw->AddText(style.fonts.small, style.fonts.smallSize,
                          ImVec2(left + 14.0f,
                                 centerY - style.fonts.smallSize * 0.5f - 1.0f),
                          uiU32(style.palette.danger), text.c_str());
            ImGui::PopFont();
            if (ImGui::IsWindowHovered() &&
                ImGui::IsMouseHoveringRect(
                    ImVec2(left, footerTop + 8.0f),
                    ImVec2(left + maxW, footerTop + footerH - 8.0f))) {
                uiTooltip(status.c_str());
            }
        }
    }

    void drawContent(Config& cfg, bool chinese,
                     const std::string& configPath, FrameResult* result) {
        const ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 win = ImGui::GetWindowSize();
        const float rail = win.x < 780.0f ? kRailWidth : kSidebarWidth;
        const float contentW = win.x - rail;
        const float padX = contentW < 560.0f ? 22.0f : 30.0f;
        const float contentX = pos.x + rail;
        const bool searching = search[0] != '\0';
        const std::vector<SearchHit> hits =
            searching ? collectSearchHits(cfg, chinese)
                      : std::vector<SearchHit>{};
        ImDrawList* draw = ImGui::GetWindowDrawList();

        const char* title =
            searching ? settingsUiText(SettingsUiText::SearchResults, chinese)
                      : settingsTabTitle(activeTab, chinese);
        draw->AddText(style.fonts.title, style.fonts.titleSize,
                      ImVec2(contentX + padX, pos.y + 20.0f),
                      uiU32(style.palette.text), title);

        const float closeBox = 28.0f;
        const ImVec2 closePos(pos.x + win.x - padX - closeBox + 4.0f,
                              pos.y + 19.0f);
        if (uiIconButton("##settings.close", UiIcon::Close, closePos, closeBox,
                         style)) {
            result->close = true;
        }
        if (ImGui::IsItemHovered()) {
            uiTooltip(settingsUiText(SettingsUiText::CloseWithEsc, chinese));
        }

        // Borderless window: the header doubles as the title bar. The button
        // stays clear of the close box so that click still lands on it.
        ImGui::SetCursorScreenPos(
            ImVec2(contentX + padX - 6.0f, pos.y + 12.0f));
        ImGui::InvisibleButton(
            "##settings.drag",
            ImVec2(contentW - padX * 2.0f - closeBox - 16.0f, 52.0f));
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        }
        dragHostWindow();

        const float bodyTop = pos.y + headerHeight();
        const float bodyH = win.y - headerHeight() - footerHeight();
        ImGui::SetCursorScreenPos(ImVec2(contentX + padX, bodyTop));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("##settings.body",
                          ImVec2(contentW - padX * 2.0f, bodyH),
                          ImGuiChildFlags_None);
        if (pendingScrollReset) {
            ImGui::SetScrollY(0.0f);
            pendingScrollReset = false;
        }
        if (searching) {
            result->changed =
                drawSearchResults(cfg, chinese, hits) || result->changed;
        } else {
            result->changed =
                drawTab(cfg, activeTab, chinese) || result->changed;
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();

        drawFooter(configPath, chinese, result);
    }

    FrameResult draw(Config* cfg, const std::string& configPath) {
        style.palette = uiPaletteFromTheme(cfg->theme);
        uiApplyStyle(style.palette);

        const UiLanguage language = resolveUiLanguage(cfg->language);
        const bool chinese = language == UiLanguage::Chinese;
        const std::string title =
            settingsUiText(SettingsUiText::SettingsWindowTitle, chinese);
        if (window && title != windowTitle) {
            windowTitle = title;
            SDL_SetWindowTitle(window, title.c_str());
        }

        // The panel is the whole client area. The borderless host window is
        // transparent, so the rounded card itself defines the silhouette and
        // the platform chrome's clip/shadow follow it.
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(vp->WorkPos);
        ImGui::SetNextWindowSize(vp->WorkSize);

        FrameResult result;
        pendingUpdateAction = UpdateAction::None;
        pendingShellIntegrationAction = ShellIntegrationAction::None;
        ImGui::PushFont(style.fonts.body, style.fonts.bodySize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(
            ImGuiStyleVar_WindowRounding,
            static_cast<float>(SettingsWindow::kCornerRadius));
        ImGui::PushStyleColor(ImGuiCol_WindowBg, style.palette.windowBg);
        ImGui::Begin("###popterm.settings", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoBringToFrontOnFocus |
                         ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoScrollbar |
                         ImGuiWindowFlags_NoScrollWithMouse);

        drawSidebar(*cfg, chinese, configPath);
        drawContent(*cfg, chinese, configPath, &result);
        result.updateAction = pendingUpdateAction;
        result.shellIntegrationAction = pendingShellIntegrationAction;

        // Latched in processEvent() so an active InputText cannot swallow it.
        // An open combo popup consumes the first Esc itself, so the panel only
        // closes on the next one.
        if (pendingClose) {
            pendingClose = false;
            result.close = true;
        }

        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        ImGui::PopFont();
        writeBack(cfg);
        return result;
    }
};

SettingsWindow::SettingsWindow() : impl_(std::make_unique<Impl>()) {}

SettingsWindow::~SettingsWindow() { shutdown(); }

Result<void> SettingsWindow::init(const Config& cfg, const Rect& screenBounds,
                                  const Rect& anchorRect, bool alwaysOnTop) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    if (impl_->initialized) return {};
    if (!impl_->createHost(screenBounds, anchorRect, alwaysOnTop)) {
        return fail("settings window: could not create the host window");
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    impl_->loadedUiFont = cfg.uiFont;
    impl_->fontMappings.clear();
    if (!uiLoadFonts(&impl_->style.fonts, cfg.uiFont,
                     &impl_->fontMappings)) {
        logWarn("settings: UI fonts fell back to the built-in face");
    }
    impl_->style.palette = uiPaletteFromTheme(cfg.theme);
    uiApplyStyle(impl_->style.palette);
    impl_->scanFonts();

    if (!ImGui_ImplSDL3_InitForSDLRenderer(impl_->window, impl_->renderer)) {
        impl_->destroyImGui();
        impl_->destroyHost();
        return fail("ImGui SDL3 backend init failed");
    }
    if (!ImGui_ImplSDLRenderer3_Init(impl_->renderer)) {
        ImGui_ImplSDL3_Shutdown();
        impl_->destroyImGui();
        impl_->destroyHost();
        return fail("ImGui SDLRenderer3 backend init failed");
    }
    impl_->initialized = true;
    return {};
}

void SettingsWindow::shutdown() {
    if (!impl_) return;
    if (impl_->initialized) {
        ImGui_ImplSDLRenderer3_Shutdown();
        ImGui_ImplSDL3_Shutdown();
        impl_->destroyImGui();
        impl_->initialized = false;
    }
    impl_->destroyHost();
    impl_->releaseTransientMemory();
}

bool SettingsWindow::ready() const { return impl_ && impl_->initialized; }

SDL_Window* SettingsWindow::window() const {
    return impl_ ? impl_->window : nullptr;
}

void SettingsWindow::show() {
    if (!impl_ || !impl_->window) return;
    if (!SDL_ShowWindow(impl_->window)) {
        logWarn("settings: SDL_ShowWindow failed: {}", SDL_GetError());
    }
}

void SettingsWindow::setCapabilities(const SettingsCapabilities& capabilities) {
    if (impl_) impl_->capabilities = capabilities;
}

void SettingsWindow::setNativePlacementSupported(bool supported) {
    if (impl_) impl_->nativePlacementSupported = supported;
}

void SettingsWindow::setAlwaysOnTop(bool onTop) {
    if (!impl_ || !impl_->window || !impl_->capabilities.alwaysOnTop) return;
    if (!SDL_SetWindowAlwaysOnTop(impl_->window, onTop)) {
        logWarn("settings: SDL_SetWindowAlwaysOnTop failed: {}",
                SDL_GetError());
    }
}

void SettingsWindow::setWindowMoveCallback(WindowMoveCallback callback) {
    if (impl_) impl_->startWindowMove = std::move(callback);
}

void SettingsWindow::open(const Config& cfg, SettingsTab initialTab) {
    if (impl_) impl_->seed(cfg, initialTab);
}

void SettingsWindow::selectTab(SettingsTab tab) {
    if (!impl_ || !impl_->initialized) return;
    impl_->activeTab = tab;
    impl_->search[0] = '\0';
    impl_->pendingScrollReset = true;
}

void SettingsWindow::setUpdateState(const UpdateUiState& state) {
    if (impl_) impl_->updateState = state;
}

void SettingsWindow::setShellIntegrationState(
    const ShellIntegrationState& state) {
    if (impl_) impl_->shellIntegrationState = state;
}

void SettingsWindow::reloadFonts(const UiFontSpec& spec) {
    if (impl_) impl_->reloadFonts(spec);
}

SettingsWindow::FrameResult SettingsWindow::frame(
    Config* draft, const std::string& configPath) {
    if (!impl_ || !impl_->initialized || !draft) return FrameResult{};

    ImGui_ImplSDL3_NewFrame();
    ImGui_ImplSDLRenderer3_NewFrame();
    impl_->stabilizeFramebufferScale();
    ImGui::NewFrame();

    const FrameResult result = impl_->draw(draft, configPath);
    ImGui::Render();

    impl_->syncRenderScale();
    if (impl_->renderScaleValid) {
        snapGlyphVerticesToPixels(ImGui::GetDrawData(), impl_->renderScaleX,
                                  impl_->renderScaleY);
    }

    // This renderer belongs to the settings window alone. Clearing to
    // transparent keeps the area outside the rounded card (and any strip a
    // resize exposes before ImGui catches up) see-through, which is what the
    // borderless transparent window and its native shadow expect.
    (void)SDL_SetRenderDrawColor(impl_->renderer, 0, 0, 0, 0);
    (void)SDL_RenderClear(impl_->renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(),
                                          impl_->renderer);
    (void)SDL_RenderPresent(impl_->renderer);
    return result;
}

void SettingsWindow::processEvent(const SDL_Event& event) {
    if (!impl_ || !impl_->initialized) return;

    if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
        // A capture cannot complete while another app owns the keyboard.
        impl_->captureIndex = -1;
    } else if (impl_->captureIndex >= 0) {
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            // A click elsewhere cancels the capture; let the click act.
            impl_->captureIndex = -1;
        } else if (event.type == SDL_EVENT_KEY_DOWN) {
            if (event.key.repeat) return;
            if (event.key.key == SDLK_ESCAPE) {
                impl_->captureIndex = -1;
                return;
            }
            if (isModifierKey(event.key.key)) return;
            std::string binding;
            if (formatHotkeyBinding(static_cast<uint32_t>(event.key.key),
                                    static_cast<uint16_t>(event.key.mod),
                                    &binding)) {
                impl_->capturedIndex = impl_->captureIndex;
                impl_->capturedText = std::move(binding);
                impl_->captureIndex = -1;
            }
            // Swallow the key either way: an unusable key must not reach
            // ImGui's navigation (or the terminal behind the panel).
            return;
        } else if (event.type == SDL_EVENT_KEY_UP ||
                   event.type == SDL_EVENT_TEXT_INPUT ||
                   event.type == SDL_EVENT_TEXT_EDITING) {
            return;
        }
    }

    // Handle Esc before ImGui: an active InputText (or the keyboard
    // navigation layer) would otherwise swallow it, so the panel could not
    // close while a field was focused.
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
        event.key.key == SDLK_ESCAPE) {
        const ImGuiPopupFlags anyPopup =
            ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel;
        // Let ImGui close an open combo/dropdown with the first Esc; the next
        // one closes the panel.
        if (!ImGui::IsPopupOpen(nullptr, anyPopup)) {
            impl_->pendingClose = true;
            return;
        }
    }

    ImGui_ImplSDL3_ProcessEvent(&event);
}

void SettingsWindow::setStatus(std::string text) {
    if (impl_) impl_->status = std::move(text);
}

}  // namespace pt
