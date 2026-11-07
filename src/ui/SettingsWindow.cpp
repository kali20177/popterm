#include "ui/SettingsWindow.h"

#include <imgui.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_sdlrenderer3.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "app/ConfigSchema.h"
#include "app/ThemeSelection.h"
#include "core/Locale.h"
#include "core/Log.h"

namespace pt {
namespace {

void copyTo(char* dst, size_t cap, const std::string& src) {
    if (cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

// Rows whose value lives in a fixed ImGui text buffer and therefore goes
// through seed()/writeBack().
bool isTextWidget(SettingsWidget widget) {
    return widget == SettingsWidget::Input ||
           widget == SettingsWidget::Hotkey ||
           widget == SettingsWidget::FontPath;
}

ImVec4 toImVec4(uint32_t v) {
    return ImVec4(static_cast<float>((v >> 16) & 0xFF) / 255.0f,
                  static_cast<float>((v >> 8) & 0xFF) / 255.0f,
                  static_cast<float>(v & 0xFF) / 255.0f, 1.0f);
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
    const ImVec4 bg = toImVec4(theme.resolve(theme.defaultBg));
    const ImVec4 fg = toImVec4(theme.resolve(theme.defaultFg));
    const ImVec4 accent = toImVec4(theme.resolve(theme.cursor));
    const ImVec4 selection = toImVec4(theme.resolve(theme.selection));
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

// Form layout: label in a fixed left column, control fills the rest.
void rowLabel(const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(150.0f);
    ImGui::SetNextItemWidth(-1.0f);
}

const char* groupLabel(SettingsGroup group, bool chinese) {
    switch (group) {
        case SettingsGroup::None:
            return nullptr;
        case SettingsGroup::Scrolling:
            return chinese ? "滚动" : "Scrolling";
        case SettingsGroup::Clipboard:
            return chinese ? "剪贴板" : "Clipboard";
        case SettingsGroup::Tabs:
            return chinese ? "标签页" : "Tabs";
    }
    std::unreachable();
}

}  // namespace

struct SettingsWindow::Impl {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    bool initialized = false;
    std::string status;
    // Esc / Cmd+S are latched from processEvent() before ImGui sees the key,
    // so they work while a text field owns the keyboard.
    bool pendingCancel = false;
    bool pendingApply = false;

    // Text edits live in fixed buffers (ImGui owns the editing state). One
    // buffer per string descriptor keeps seed()/writeBack() table loops
    // instead of a hand-copied field list. `seeded` holds exactly what was
    // copied into each buffer, so writeBack() can leave an untouched value
    // (including one too long for the buffer) alone.
    std::vector<std::array<char, 512>> text;
    std::vector<std::string> seeded;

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

    void seed(const Config& cfg) {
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
                    logWarn("settings: %s is longer than %zu bytes and is "
                            "shown truncated",
                            configKeyName(key).c_str(), text[i].size() - 1);
                }
            }
        }
        status.clear();
        pendingCancel = false;
        pendingApply = false;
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

    void drawRow(Config& cfg, const ConfigKey& key, bool chinese) {
        // The active theme-file row only exists while a file is in use.
        if (key.widget == SettingsWidget::ThemeFileInfo &&
            cfg.themeFile.empty()) {
            return;
        }
        const char* label = chinese ? key.labelZh : key.labelEn;
        if (label) rowLabel(label);
        const std::string id = "##" + configKeyName(key);

        switch (key.widget) {
            case SettingsWidget::Checkbox: {
                if (bool* value = configBoolField(cfg, key)) {
                    ImGui::Checkbox(id.c_str(), value);
                }
                break;
            }
            case SettingsWidget::SliderInt: {
                if (int* value = configIntField(cfg, key)) {
                    ImGui::SliderInt(id.c_str(), value,
                                     static_cast<int>(key.uiMin),
                                     static_cast<int>(key.uiMax));
                }
                break;
            }
            case SettingsWidget::SliderFloat: {
                if (float* value = configFloatField(cfg, key)) {
                    ImGui::SliderFloat(id.c_str(), value,
                                       static_cast<float>(key.uiMin),
                                       static_cast<float>(key.uiMax), "%.2f");
                }
                break;
            }
            case SettingsWidget::ScrollbackMb: {
                // The config stores bytes; the panel works in whole MB.
                if (int* value = configIntField(cfg, key)) {
                    int mb = *value / (1024 * 1024);
                    if (ImGui::SliderInt(id.c_str(), &mb,
                                         static_cast<int>(key.uiMin),
                                         static_cast<int>(key.uiMax))) {
                        *value = mb * 1024 * 1024;
                    }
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
                if (ImGui::Combo(id.c_str(), &selected, items.data(), count)) {
                    key.enumSet(cfg, key.enumValues[selected].value);
                }
                break;
            }
            case SettingsWidget::Input:
            case SettingsWidget::Hotkey: {
                std::array<char, 512>& value = buffer(key);
                ImGui::InputText(id.c_str(), value.data(), value.size());
                break;
            }
            case SettingsWidget::FontPath: {
                std::array<char, 512>& value = buffer(key);
                const char* hint = chinese ? key.hintZh : key.hintEn;
                ImGui::InputTextWithHint(id.c_str(), hint ? hint : "",
                                         value.data(), value.size());
                break;
            }
            case SettingsWidget::ThemePicker:
                themeCombo(&cfg, chinese ? "自定义" : "Custom");
                break;
            case SettingsWidget::ThemeFileInfo: {
                const std::string name =
                    std::filesystem::path(cfg.themeFile).filename().string();
                ImGui::TextDisabled("%s", name.c_str());
                break;
            }
            case SettingsWidget::None:
                break;
        }

        const char* tooltip = chinese ? key.tooltipZh : key.tooltipEn;
        if (tooltip && ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", tooltip);
        }
    }

    void drawTab(Config& cfg, SettingsTab tab, bool chinese) {
        SettingsGroup group = SettingsGroup::None;
        for (const ConfigKey* key : settingsKeys(tab)) {
            if (key->group != group) {
                group = key->group;
                if (const char* label = groupLabel(group, chinese)) {
                    ImGui::SeparatorText(label);
                }
            }
            drawRow(cfg, *key, chinese);
        }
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
        bool loaded = false;
        for (const std::string& path : candidates) {
            if (!std::filesystem::exists(path)) continue;
            if (io.Fonts->AddFontFromFileTTF(path.c_str(), 16.0f) != nullptr) {
                loaded = true;
                break;
            }
        }
        if (!loaded) io.Fonts->AddFontDefault();

        // Merge a CJK face for the Chinese UI. The simplified-common range
        // covers every label and every setting text a user is likely to type;
        // loading it up front makes switching languages instant.
        static const ImWchar* const kCjkRanges =
            io.Fonts->GetGlyphRangesChineseSimplifiedCommon();
        std::vector<std::string> cjkCandidates;
#if defined(__APPLE__)
        cjkCandidates.push_back("/System/Library/Fonts/Hiragino Sans GB.ttc");
        cjkCandidates.push_back(
            "/System/Library/Fonts/Supplemental/Arial Unicode.ttf");
        cjkCandidates.push_back("/Library/Fonts/Arial Unicode.ttf");
#else
        // Single-file SC OTFs are common in distro packages, alongside the
        // region-suffixed TTC collections.
        cjkCandidates.push_back(
            "/usr/share/fonts/opentype/noto/NotoSansCJKsc-Regular.otf");
        cjkCandidates.push_back(
            "/usr/share/fonts/noto-cjk/NotoSansCJKsc-Regular.otf");
        cjkCandidates.push_back(
            "/usr/share/fonts/google-noto-cjk/NotoSansCJKsc-Regular.otf");
        cjkCandidates.push_back(
            "/usr/local/share/fonts/NotoSansCJKsc-Regular.otf");
        cjkCandidates.push_back(
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc");
        cjkCandidates.push_back(
            "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc");
        cjkCandidates.push_back(
            "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc");
        cjkCandidates.push_back(
            "/usr/share/fonts/truetype/arphic/uming.ttc");
#endif
        for (const std::string& path : cjkCandidates) {
            if (!std::filesystem::exists(path)) continue;
            ImFontConfig merge;
            merge.MergeMode = true;
            merge.PixelSnapH = true;
            merge.FontNo = 0;
            if (io.Fonts->AddFontFromFileTTF(path.c_str(), 16.0f, &merge,
                                             kCjkRanges) != nullptr) {
                logInfo("settings: merged CJK font %s", path.c_str());
                break;
            }
            logWarn("settings: could not load CJK font %s", path.c_str());
        }
        return loaded;
    }

    void themeCombo(Config* cfg, const char* customLabel) {
        // The selection/apply rules live in app/ThemeSelection so the panel
        // and the tests share exactly one implementation.
        const std::vector<ThemeChoice> choices = themeChoices(customLabel);
        std::vector<const char*> items;
        items.reserve(choices.size());
        for (const ThemeChoice& choice : choices) {
            items.push_back(choice.label.c_str());
        }
        int selected = themeSelection(*cfg);
        if (ImGui::Combo("##theme", &selected, items.data(),
                         static_cast<int>(items.size())) &&
            selected >= 0 && selected < static_cast<int>(choices.size())) {
            selectThemeChoice(
                cfg, choices[static_cast<std::size_t>(selected)].preset);
        }
    }

    Action draw(Config* cfg, const std::string& configPath) {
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

        const UiLanguage language = resolveUiLanguage(cfg->language);
        const bool zh = language == UiLanguage::Chinese;
        auto T = [zh](const char* en, const char* zhText) {
            return zh ? zhText : en;
        };

        ImGui::TextUnformatted(T("Settings", "设置"));
        ImGui::SameLine();
        ImGui::TextDisabled(
            "%s",
            T("Esc cancels - Cmd/Ctrl+S applies", "Esc 取消 - Cmd/Ctrl+S 应用"));
        ImGui::Separator();

        const float footerH = ImGui::GetFrameHeightWithSpacing() + 6.0f;
        ImGui::BeginChild("body", ImVec2(0, -footerH),
                          ImGuiChildFlags_None);
        // Explicit literal format (not a translated format string) so the
        // compiler can check the arguments; user text is always an argument.
        const std::string configLine =
            std::string(T("Config: ", "配置文件：")) + configPath;
        ImGui::TextDisabled("%s", configLine.c_str());
        ImGui::Spacing();

        if (ImGui::BeginTabBar("tabs")) {
            const std::string appearanceTab =
                std::string(T("Appearance", "外观")) + "###appearance";
            if (ImGui::BeginTabItem(appearanceTab.c_str())) {
                drawTab(*cfg, SettingsTab::Appearance, zh);
                ImGui::EndTabItem();
            }
            const std::string windowTab =
                std::string(T("Window", "窗口")) + "###window";
            if (ImGui::BeginTabItem(windowTab.c_str())) {
                drawTab(*cfg, SettingsTab::Window, zh);
                ImGui::EndTabItem();
            }
            const std::string terminalTab =
                std::string(T("Terminal", "终端")) + "###terminal";
            if (ImGui::BeginTabItem(terminalTab.c_str())) {
                drawTab(*cfg, SettingsTab::Terminal, zh);
                ImGui::EndTabItem();
            }
            const std::string behaviorTab =
                std::string(T("Behavior", "行为")) + "###behavior";
            if (ImGui::BeginTabItem(behaviorTab.c_str())) {
                drawTab(*cfg, SettingsTab::Behavior, zh);
                ImGui::EndTabItem();
            }
            const std::string shortcutsTab =
                std::string(T("Shortcuts", "快捷键")) + "###shortcuts";
            if (ImGui::BeginTabItem(shortcutsTab.c_str())) {
                ImGui::TextDisabled(
                    "%s", T("Syntax: ctrl+shift+up, super+c, alt+f1. "
                            "Empty disables.",
                            "语法：ctrl+shift+up、super+c、alt+f1；留空表示禁用。"));
                ImGui::Spacing();
                drawTab(*cfg, SettingsTab::Shortcuts, zh);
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
            ImGui::TextDisabled("%s",
                                T("Cmd/Ctrl+S to apply", "Cmd/Ctrl+S 应用"));
        }
        ImGui::SameLine();
        const float buttonsWidth = 240.0f;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
                                      ImGui::GetWindowWidth() - buttonsWidth));
        if (ImGui::Button(T("Apply & Save", "应用并保存"), ImVec2(140, 0))) {
            action = Action::Apply;
        }
        ImGui::SameLine();
        if (ImGui::Button(T("Cancel", "取消"), ImVec2(88, 0))) {
            action = Action::Cancel;
        }

        // Latched in processEvent() so an active InputText cannot swallow
        // them. An open combo popup consumes the first Esc itself, so the
        // panel only cancels on the next one.
        if (pendingCancel) {
            pendingCancel = false;
            action = Action::Cancel;
        } else if (pendingApply) {
            pendingApply = false;
            action = Action::Apply;
        }

        writeBack(cfg);
        if (action == Action::Apply) {
            const std::string problem = validateSettings(cfg, zh, configPath);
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

Result<void> SettingsWindow::init(SDL_Window* window, SDL_Renderer* renderer,
                                  const Config& cfg) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    if (impl_->initialized) return {};
    if (!window || !renderer) {
        return fail("settings window: no SDL window/renderer");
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
        ImGui::DestroyContext();
        return fail("ImGui SDL3 backend init failed");
    }
    if (!ImGui_ImplSDLRenderer3_Init(renderer)) {
        ImGui_ImplSDL3_Shutdown();
        ImGui::DestroyContext();
        return fail("ImGui SDLRenderer3 backend init failed");
    }
    impl_->initialized = true;
    return {};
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
    if (!impl_ || !impl_->initialized) return;

    // Handle the panel shortcuts before ImGui: an active InputText (or the
    // keyboard navigation layer) would otherwise consume them, so Esc could
    // not cancel and Cmd/Ctrl+S could not apply while a field was focused.
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat) {
        const SDL_Keymod mod = event.key.mod;
        if (event.key.key == SDLK_ESCAPE) {
            const ImGuiPopupFlags anyPopup =
                ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel;
            // Let ImGui close an open combo/dropdown with the first Esc; the
            // next one cancels the panel.
            if (!ImGui::IsPopupOpen(nullptr, anyPopup)) {
                impl_->pendingCancel = true;
                return;
            }
        } else if (event.key.key == SDLK_S &&
                   (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0) {
            impl_->pendingApply = true;
            return;
        }
    }

    ImGui_ImplSDL3_ProcessEvent(&event);
}

void SettingsWindow::setStatus(std::string text) {
    if (impl_) impl_->status = std::move(text);
}

}  // namespace pt
