#include "ui/SettingsWindow.h"

#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_sdlrenderer3.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "core/Hotkey.h"
#include "core/Log.h"

namespace pt {
namespace {

void copyTo(char* dst, size_t cap, const std::string& src) {
    if (cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

ImVec4 colorOf(const Color& c, const Theme& theme, int depth = 0) {
    switch (c.kind()) {
        case Color::kRgb: {
            const uint32_t v = c.rgbValue();
            return ImVec4(static_cast<float>((v >> 16) & 0xFF) / 255.0f,
                          static_cast<float>((v >> 8) & 0xFF) / 255.0f,
                          static_cast<float>(v & 0xFF) / 255.0f, 1.0f);
        }
        case Color::kPalette:
            if (depth < 4) {
                return colorOf(theme.palette[c.index() & 0xFFu], theme,
                               depth + 1);
            }
            break;
        case Color::kDefaultFg:
            if (depth < 4) {
                return colorOf(theme.defaultFg, theme, depth + 1);
            }
            break;
        case Color::kDefaultBg:
            if (depth < 4) {
                return colorOf(theme.defaultBg, theme, depth + 1);
            }
            break;
    }
    return ImVec4(1, 1, 1, 1);
}

ImVec4 mix(const ImVec4& a, const ImVec4& b, float t) {
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                  a.z + (b.z - a.z) * t, 1.0f);
}

ImVec4 withAlpha(ImVec4 c, float alpha) {
    c.w = alpha;
    return c;
}

void applyStyle(const Theme& theme) {
    const ImVec4 bg = colorOf(theme.defaultBg, theme);
    const ImVec4 fg = colorOf(theme.defaultFg, theme);
    const ImVec4 accent = colorOf(theme.cursor, theme);
    const ImVec4 selection = colorOf(theme.selection, theme);
    const ImVec4 frame = mix(bg, fg, 0.08f);
    const ImVec4 frameHover = mix(bg, fg, 0.16f);
    const ImVec4 panel = mix(bg, fg, 0.03f);

    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 10.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 5.0f;
    style.PopupRounding = 6.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 5.0f;
    style.WindowPadding = ImVec2(16.0f, 14.0f);
    style.FramePadding = ImVec2(9.0f, 5.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.ScrollbarRounding = 6.0f;

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = fg;
    c[ImGuiCol_TextDisabled] = mix(fg, bg, 0.45f);
    c[ImGuiCol_WindowBg] = withAlpha(panel, 0.985f);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = mix(bg, fg, 0.06f);
    c[ImGuiCol_Border] = withAlpha(mix(bg, fg, 0.25f), 0.8f);
    c[ImGuiCol_FrameBg] = frame;
    c[ImGuiCol_FrameBgHovered] = frameHover;
    c[ImGuiCol_FrameBgActive] = mix(bg, fg, 0.22f);
    c[ImGuiCol_TitleBg] = bg;
    c[ImGuiCol_TitleBgActive] = bg;
    c[ImGuiCol_MenuBarBg] = bg;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = mix(bg, fg, 0.25f);
    c[ImGuiCol_ScrollbarGrabHovered] = mix(bg, fg, 0.35f);
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = mix(accent, fg, 0.3f);
    c[ImGuiCol_Button] = frame;
    c[ImGuiCol_ButtonHovered] = frameHover;
    c[ImGuiCol_ButtonActive] = mix(bg, fg, 0.24f);
    c[ImGuiCol_Header] = withAlpha(selection, 0.8f);
    c[ImGuiCol_HeaderHovered] = withAlpha(selection, 0.55f);
    c[ImGuiCol_HeaderActive] = withAlpha(selection, 0.95f);
    c[ImGuiCol_Separator] = withAlpha(mix(bg, fg, 0.22f), 0.8f);
    c[ImGuiCol_Tab] = mix(bg, fg, 0.05f);
    c[ImGuiCol_TabHovered] = mix(bg, fg, 0.14f);
    c[ImGuiCol_TabSelected] = mix(bg, fg, 0.11f);
    c[ImGuiCol_TabDimmed] = mix(bg, fg, 0.03f);
    c[ImGuiCol_TabDimmedSelected] = mix(bg, fg, 0.08f);
    c[ImGuiCol_TextSelectedBg] = withAlpha(selection, 0.7f);
}

const char* kPlacements[] = {"center",      "cursor-screen", "dropdown-top",
                             "bottom",      "left",          "right"};

// Form layout: label in a fixed left column, control fills the rest.
void rowLabel(const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(150.0f);
    ImGui::SetNextItemWidth(-1.0f);
}

std::string validate(const Config& cfg) {
    if (!cfg.font.path.empty() &&
        !std::filesystem::exists(cfg.font.path)) {
        return "Font file not found: " + cfg.font.path;
    }
    struct Key {
        const char* label;
        const std::string* value;
    };
    const Key keys[] = {
        {"hotkey", &cfg.hotkey},
        {"settings", &cfg.keySettings},
        {"scroll_up", &cfg.keyScrollUp},
        {"scroll_down", &cfg.keyScrollDown},
        {"page_up", &cfg.keyPageUp},
        {"page_down", &cfg.keyPageDown},
        {"scroll_top", &cfg.keyScrollTop},
        {"scroll_bottom", &cfg.keyScrollBottom},
        {"copy", &cfg.keyCopy},
        {"paste", &cfg.keyPaste},
    };
    for (const Key& k : keys) {
        if (k.value->empty()) continue;  // disabled
        HotkeySpec spec;
        std::string err;
        if (!parseHotkey(*k.value, &spec, &err)) {
            return std::string("keys.") + k.label + ": " + err;
        }
    }
    return {};
}

}  // namespace

struct SettingsWindow::Impl {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    bool initialized = false;
    std::string status;

    // Text edits live in fixed buffers (ImGui owns the editing state).
    char fontPath[512] = {};
    char hotkey[128] = {};
    char keySettings[128] = {};
    char keyScrollUp[128] = {};
    char keyScrollDown[128] = {};
    char keyPageUp[128] = {};
    char keyPageDown[128] = {};
    char keyScrollTop[128] = {};
    char keyScrollBottom[128] = {};
    char keyCopy[128] = {};
    char keyPaste[128] = {};

    void seed(const Config& cfg) {
        copyTo(fontPath, sizeof(fontPath), cfg.font.path);
        copyTo(hotkey, sizeof(hotkey), cfg.hotkey);
        copyTo(keySettings, sizeof(keySettings), cfg.keySettings);
        copyTo(keyScrollUp, sizeof(keyScrollUp), cfg.keyScrollUp);
        copyTo(keyScrollDown, sizeof(keyScrollDown), cfg.keyScrollDown);
        copyTo(keyPageUp, sizeof(keyPageUp), cfg.keyPageUp);
        copyTo(keyPageDown, sizeof(keyPageDown), cfg.keyPageDown);
        copyTo(keyScrollTop, sizeof(keyScrollTop), cfg.keyScrollTop);
        copyTo(keyScrollBottom, sizeof(keyScrollBottom), cfg.keyScrollBottom);
        copyTo(keyCopy, sizeof(keyCopy), cfg.keyCopy);
        copyTo(keyPaste, sizeof(keyPaste), cfg.keyPaste);
        status.clear();
    }

    void writeBack(Config* cfg) {
        cfg->font.path = fontPath;
        cfg->hotkey = hotkey;
        cfg->keySettings = keySettings;
        cfg->keyScrollUp = keyScrollUp;
        cfg->keyScrollDown = keyScrollDown;
        cfg->keyPageUp = keyPageUp;
        cfg->keyPageDown = keyPageDown;
        cfg->keyScrollTop = keyScrollTop;
        cfg->keyScrollBottom = keyScrollBottom;
        cfg->keyCopy = keyCopy;
        cfg->keyPaste = keyPaste;
    }

    bool loadFont(const Config& cfg) {
        ImGuiIO& io = ImGui::GetIO();
        std::vector<std::string> candidates;
        if (!cfg.font.path.empty()) candidates.push_back(cfg.font.path);
#if defined(__APPLE__)
        candidates.push_back("/System/Library/Fonts/SFNSMono.ttf");
        candidates.push_back("/System/Library/Fonts/Menlo.ttc");
#else
        candidates.push_back(
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf");
        candidates.push_back(
            "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf");
#endif
        for (const std::string& path : candidates) {
            if (!std::filesystem::exists(path)) continue;
            if (io.Fonts->AddFontFromFileTTF(path.c_str(), 16.0f) != nullptr) {
                return true;
            }
        }
        io.Fonts->AddFontDefault();
        return false;
    }

    void themeCombo(Config* cfg) {
        const int current = matchThemePreset(cfg->theme);
        const int presetCount = themePresetCount();
        std::vector<const char*> items;
        std::vector<int> map;
        items.push_back("Custom");
        map.push_back(-1);
        for (int i = 0; i < presetCount; ++i) {
            items.push_back(themePresetName(i));
            map.push_back(i);
        }
        int selected = 0;
        for (int i = 0; i < static_cast<int>(map.size()); ++i) {
            if (map[i] == current) {
                selected = i;
                break;
            }
        }
        if (ImGui::Combo("##theme", &selected, items.data(),
                         static_cast<int>(items.size()))) {
            if (map[selected] >= 0) applyThemePreset(map[selected], &cfg->theme);
        }
    }

    Action draw(Config* cfg, const std::string& configPath) {
        ImGuiIO& io = ImGui::GetIO();
        applyStyle(cfg->theme);

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::GetBackgroundDrawList()->AddRectFilled(
            vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
            IM_COL32(0, 0, 0, 150));

        const ImVec2 size(std::min(vp->WorkSize.x - 32.0f, 880.0f),
                          std::min(vp->WorkSize.y - 32.0f, 560.0f));
        ImGui::SetNextWindowPos(
            ImVec2(vp->WorkPos.x + (vp->WorkSize.x - size.x) * 0.5f,
                   vp->WorkPos.y + (vp->WorkSize.y - size.y) * 0.5f),
            ImGuiCond_Always);
        ImGui::SetNextWindowSize(size, ImGuiCond_Always);

        Action action = Action::None;
        ImGui::Begin(
            "popterm settings", nullptr,
            ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                ImGuiWindowFlags_NoSavedSettings);

        ImGui::TextUnformatted("Settings");
        ImGui::SameLine();
        ImGui::TextDisabled("Esc cancels - Cmd/Ctrl+S applies");
        ImGui::Separator();

        const float footerH = ImGui::GetFrameHeightWithSpacing() + 6.0f;
        ImGui::BeginChild("body", ImVec2(0, -footerH),
                          ImGuiChildFlags_None);
        ImGui::TextDisabled("Config: %s", configPath.c_str());
        ImGui::Spacing();

        if (ImGui::BeginTabBar("tabs")) {
            if (ImGui::BeginTabItem("Appearance")) {
                rowLabel("Font file");
                ImGui::InputTextWithHint(
                    "##font", "system default / Nerd Font Mono path", fontPath,
                    sizeof(fontPath));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "Empty = system monospace. Point this at a Nerd Font "
                        "Mono file for icons.");
                }
                rowLabel("Font size");
                ImGui::SliderInt("##font_size", &cfg->font.px, 8, 40);
                rowLabel("Line height");
                ImGui::SliderFloat("##line_height", &cfg->font.lineHeight, 0.8f,
                                   2.0f, "%.2f");
                rowLabel("Theme");
                themeCombo(cfg);
                rowLabel("Padding");
                ImGui::SliderInt("##padding", &cfg->paddingPx, 0, 40);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Window")) {
                rowLabel("Placement");
                int placement = static_cast<int>(cfg->window.placement);
                if (ImGui::Combo("##placement", &placement, kPlacements,
                                 IM_ARRAYSIZE(kPlacements))) {
                    cfg->window.placement =
                        static_cast<PlacementMode>(placement);
                }
                rowLabel("Width");
                ImGui::SliderInt("##width", &cfg->window.widthPx, 400, 3000);
                rowLabel("Height");
                ImGui::SliderInt("##height", &cfg->window.heightPx, 200, 2000);
                rowLabel("Animate");
                ImGui::Checkbox("##animate", &cfg->window.animation.enabled);
                rowLabel("Duration (ms)");
                ImGui::SliderInt("##duration",
                                 &cfg->window.animation.durationMs, 0, 1000);
                rowLabel("Corner radius");
                ImGui::SliderInt("##radius", &cfg->window.cornerRadiusPx, 0,
                                 32);
                rowLabel("Shadow");
                ImGui::Checkbox("##shadow", &cfg->window.shadow);
                rowLabel("Always on top");
                ImGui::Checkbox("##ontop", &cfg->window.alwaysOnTop);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Terminal")) {
                rowLabel("Scrollback (MB)");
                int mb = cfg->scrollbackBytes / (1024 * 1024);
                if (ImGui::SliderInt("##scrollback", &mb, 0, 64)) {
                    cfg->scrollbackBytes = mb * 1024 * 1024;
                }
                rowLabel("Cursor");
                static const char* cursors[] = {"block", "underline", "bar"};
                int shape = std::clamp(cfg->cursorShape - 1, 0, 2);
                if (ImGui::Combo("##cursor", &shape, cursors, 3)) {
                    cfg->cursorShape = shape + 1;
                }
                rowLabel("Cursor blink");
                ImGui::Checkbox("##blink", &cfg->cursorBlink);
                rowLabel("Bell");
                static const char* bells[] = {"visual", "audible", "off"};
                int bell = std::clamp(static_cast<int>(cfg->bell), 0, 2);
                if (ImGui::Combo("##bell", &bell, bells, 3)) {
                    cfg->bell = static_cast<BellMode>(bell);
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Behavior")) {
                rowLabel("Hide on focus loss");
                ImGui::Checkbox("##hide_focus", &cfg->hideOnFocusLoss);
                rowLabel("Hide delay (ms)");
                ImGui::SliderInt("##hide_delay", &cfg->hideDelayMs, 0, 2000);
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Shortcuts")) {
                ImGui::TextDisabled(
                    "Syntax: ctrl+shift+up, super+c, alt+f1. Empty disables.");
                ImGui::Spacing();
                rowLabel("Show / hide");
                ImGui::InputText("##hotkey", hotkey, sizeof(hotkey));
                rowLabel("Open settings");
                ImGui::InputText("##settings_key", keySettings,
                                 sizeof(keySettings));
                ImGui::SeparatorText("Scrolling");
                rowLabel("Scroll up");
                ImGui::InputText("##scroll_up", keyScrollUp,
                                 sizeof(keyScrollUp));
                rowLabel("Scroll down");
                ImGui::InputText("##scroll_down", keyScrollDown,
                                 sizeof(keyScrollDown));
                rowLabel("Page up");
                ImGui::InputText("##page_up", keyPageUp, sizeof(keyPageUp));
                rowLabel("Page down");
                ImGui::InputText("##page_down", keyPageDown,
                                 sizeof(keyPageDown));
                rowLabel("History top");
                ImGui::InputText("##scroll_top", keyScrollTop,
                                 sizeof(keyScrollTop));
                rowLabel("Live bottom");
                ImGui::InputText("##scroll_bottom", keyScrollBottom,
                                 sizeof(keyScrollBottom));
                ImGui::SeparatorText("Clipboard");
                rowLabel("Copy");
                ImGui::InputText("##copy", keyCopy, sizeof(keyCopy));
                rowLabel("Paste");
                ImGui::InputText("##paste", keyPaste, sizeof(keyPaste));
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();

        ImGui::Separator();
        if (!status.empty()) {
            ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.45f, 1.0f), "%s",
                               status.c_str());
        } else {
            ImGui::TextDisabled("Cmd/Ctrl+S to apply");
        }
        ImGui::SameLine();
        const float buttonsWidth = 240.0f;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
                                      ImGui::GetWindowWidth() - buttonsWidth));
        if (ImGui::Button("Apply & Save", ImVec2(140, 0))) {
            action = Action::Apply;
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(88, 0))) {
            action = Action::Cancel;
        }

        if (!ImGui::IsAnyItemActive()) {
            if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
                action = Action::Cancel;
            }
            if ((io.KeySuper || io.KeyCtrl) &&
                ImGui::IsKeyPressed(ImGuiKey_S, false)) {
                action = Action::Apply;
            }
        }

        writeBack(cfg);
        if (action == Action::Apply) {
            const std::string problem = validate(*cfg);
            if (!problem.empty()) {
                status = problem;
                action = Action::None;
            }
        }
        ImGui::End();
        return action;
    }
};

SettingsWindow::SettingsWindow() : impl_(std::make_unique<Impl>()) {}

SettingsWindow::~SettingsWindow() { shutdown(); }

bool SettingsWindow::init(SDL_Window* window, SDL_Renderer* renderer,
                          const Config& cfg, std::string* err) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    if (impl_->initialized) return true;
    if (!window || !renderer) {
        if (err) *err = "settings window: no SDL window/renderer";
        return false;
    }
    impl_->window = window;
    impl_->renderer = renderer;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    ImGui::StyleColorsDark();
    applyStyle(cfg.theme);
    impl_->loadFont(cfg);

    if (!ImGui_ImplSDL3_InitForSDLRenderer(window, renderer)) {
        if (err) *err = "ImGui SDL3 backend init failed";
        ImGui::DestroyContext();
        return false;
    }
    if (!ImGui_ImplSDLRenderer3_Init(renderer)) {
        if (err) *err = "ImGui SDLRenderer3 backend init failed";
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return false;
    }
    impl_->initialized = true;
    return true;
}

void SettingsWindow::shutdown() {
    if (!impl_ || !impl_->initialized) return;
    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    impl_->initialized = false;
    impl_->window = nullptr;
    impl_->renderer = nullptr;
}

bool SettingsWindow::ready() const { return impl_ && impl_->initialized; }

void SettingsWindow::open(const Config& cfg) {
    if (impl_) impl_->seed(cfg);
}

SettingsWindow::Action SettingsWindow::frame(Config* draft,
                                             const std::string& configPath) {
    if (!impl_ || !impl_->initialized || !draft) return Action::None;

    ImGui_ImplSDL3_NewFrame();
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui::NewFrame();

    const Action action = impl_->draw(draft, configPath);
    ImGui::Render();
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(),
                                          impl_->renderer);
    return action;
}

void SettingsWindow::processEvent(const SDL_Event& event) {
    if (impl_ && impl_->initialized) {
        ImGui_ImplSDL3_ProcessEvent(&event);
    }
}

void SettingsWindow::setStatus(std::string text) {
    if (impl_) impl_->status = std::move(text);
}

}  // namespace pt
