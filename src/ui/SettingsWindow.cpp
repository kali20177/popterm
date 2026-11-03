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

// Form layout: label in a fixed left column, control fills the rest.
void rowLabel(const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(150.0f);
    ImGui::SetNextItemWidth(-1.0f);
}

std::string validate(const Config& cfg, bool chinese) {
    if (!cfg.font.path.empty() &&
        !std::filesystem::exists(cfg.font.path)) {
        return std::string(chinese ? "找不到字体文件：" : "Font file not found: ") +
               cfg.font.path;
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
        {"new_tab", &cfg.keyNewTab},
        {"close_tab", &cfg.keyCloseTab},
        {"next_tab", &cfg.keyNextTab},
        {"prev_tab", &cfg.keyPrevTab},
    };
    for (const Key& k : keys) {
        if (k.value->empty()) continue;  // disabled
        HotkeySpec spec;
        std::string err;
        if (!parseHotkey(*k.value, &spec, &err)) {
            return std::string(chinese ? "快捷键 " : "keys.") + k.label +
                   ": " + err;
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
    // Esc / Cmd+S are latched from processEvent() before ImGui sees the key,
    // so they work while a text field owns the keyboard.
    bool pendingCancel = false;
    bool pendingApply = false;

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
    char keyNewTab[128] = {};
    char keyCloseTab[128] = {};
    char keyNextTab[128] = {};
    char keyPrevTab[128] = {};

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
        copyTo(keyNewTab, sizeof(keyNewTab), cfg.keyNewTab);
        copyTo(keyCloseTab, sizeof(keyCloseTab), cfg.keyCloseTab);
        copyTo(keyNextTab, sizeof(keyNextTab), cfg.keyNextTab);
        copyTo(keyPrevTab, sizeof(keyPrevTab), cfg.keyPrevTab);
        status.clear();
        pendingCancel = false;
        pendingApply = false;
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
        cfg->keyNewTab = keyNewTab;
        cfg->keyCloseTab = keyCloseTab;
        cfg->keyNextTab = keyNextTab;
        cfg->keyPrevTab = keyPrevTab;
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
        // "Custom" is selected when there is no preset name (or an external
        // file is active), or when the colours no longer match the named
        // preset. Matching only on colours would snap back to the preset right
        // after the user chose Custom with those same colours.
        const int matched = matchThemePreset(cfg->theme);
        int current = -1;
        if (cfg->themeFile.empty() && !cfg->themeName.empty() && matched >= 0 &&
            cfg->themeName == themePresetSlug(matched)) {
            current = matched;
        }
        const int presetCount = themePresetCount();
        std::vector<const char*> items;
        std::vector<int> map;
        items.push_back(customLabel);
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
            if (map[selected] >= 0) {
                // A preset brings the full 16-colour palette; an external
                // theme file would otherwise override it again on the next
                // reload.
                applyThemePreset(map[selected], &cfg->theme);
                cfg->themeName = themePresetSlug(map[selected]);
                cfg->themeFile.clear();
            } else {
                // "Custom" keeps the colours currently shown but detaches
                // them from a preset/file. Config::diff emits the palette and
                // the base colours when name/file change, so a reload keeps
                // exactly these colours instead of falling back to a preset.
                cfg->themeName.clear();
                cfg->themeFile.clear();
            }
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
                rowLabel(T("Font file", "字体文件"));
                ImGui::InputTextWithHint(
                    "##font",
                    T("system default / Nerd Font Mono path",
                      "系统默认 / Nerd Font Mono 路径"),
                    fontPath, sizeof(fontPath));
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "%s",
                        T("Empty = system monospace. Point this at a Nerd Font "
                          "Mono file for icons.",
                          "留空使用系统等宽字体；Nerd Font Mono 文件可显示图标。"));
                }
                rowLabel(T("Font size", "字号"));
                ImGui::SliderInt("##font_size", &cfg->font.px, 8, 40);
                rowLabel(T("Line height", "行高"));
                ImGui::SliderFloat("##line_height", &cfg->font.lineHeight, 0.8f,
                                   2.0f, "%.2f");
                rowLabel(T("Theme", "主题"));
                themeCombo(cfg, T("Custom", "自定义"));
                if (!cfg->themeFile.empty()) {
                    rowLabel(T("Theme file", "主题文件"));
                    ImGui::TextDisabled(
                        "%s",
                        std::filesystem::path(cfg->themeFile)
                            .filename()
                            .string()
                            .c_str());
                }
                rowLabel(T("Padding", "内边距"));
                ImGui::SliderInt("##padding", &cfg->paddingPx, 0, 40);
                ImGui::EndTabItem();
            }
            const std::string windowTab =
                    std::string(T("Window", "窗口")) + "###window";
                if (ImGui::BeginTabItem(windowTab.c_str())) {
                rowLabel(T("Placement", "弹出位置"));
                static const char* const kPlacementsEn[] = {
                    "center", "cursor-screen", "dropdown-top",
                    "bottom", "left",          "right"};
                static const char* const kPlacementsZh[] = {
                    "居中", "跟随光标屏幕", "顶部下拉",
                    "底部", "左侧",         "右侧"};
                const char* const* placements =
                    zh ? kPlacementsZh : kPlacementsEn;
                int placement = static_cast<int>(cfg->window.placement);
                if (ImGui::Combo("##placement", &placement, placements,
                                 IM_ARRAYSIZE(kPlacementsEn))) {
                    cfg->window.placement =
                        static_cast<PlacementMode>(placement);
                }
                rowLabel(T("Width", "宽度"));
                ImGui::SliderInt("##width", &cfg->window.widthPx, 400, 3000);
                rowLabel(T("Height", "高度"));
                ImGui::SliderInt("##height", &cfg->window.heightPx, 200, 2000);
                rowLabel(T("Animate", "动画"));
                ImGui::Checkbox("##animate", &cfg->window.animation.enabled);
                rowLabel(T("Duration (ms)", "时长（毫秒）"));
                ImGui::SliderInt("##duration",
                                 &cfg->window.animation.durationMs, 0, 1000);
                rowLabel(T("Corner radius", "圆角半径"));
                ImGui::SliderInt("##radius", &cfg->window.cornerRadiusPx, 0,
                                 32);
                rowLabel(T("Shadow", "阴影"));
                ImGui::Checkbox("##shadow", &cfg->window.shadow);
                rowLabel(T("Always on top", "置顶"));
                ImGui::Checkbox("##ontop", &cfg->window.alwaysOnTop);
                rowLabel(T("Opacity", "透明度"));
                ImGui::SliderFloat("##opacity", &cfg->window.opacity, 0.30f,
                                   1.0f, "%.2f");
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "%s", T("Whole-window transparency; text fades with "
                                "it.",
                                "整窗半透明，文字也会一起变淡。"));
                }
                rowLabel(T("Show tab bar", "显示标签栏"));
                ImGui::Checkbox("##tabbar", &cfg->showTabBar);
                rowLabel(T("Tab bar height", "标签栏高度"));
                ImGui::SliderInt("##tabbar_h", &cfg->tabBarHeightPx, 0, 60);
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "%s", T("0 = fit the font's line height",
                                "0 = 按字体行高自动"));
                }
                ImGui::EndTabItem();
            }
            const std::string terminalTab =
                    std::string(T("Terminal", "终端")) + "###terminal";
                if (ImGui::BeginTabItem(terminalTab.c_str())) {
                rowLabel(T("Scrollback (MB)", "回滚缓冲（MB）"));
                int mb = cfg->scrollbackBytes / (1024 * 1024);
                if (ImGui::SliderInt("##scrollback", &mb, 0, 64)) {
                    cfg->scrollbackBytes = mb * 1024 * 1024;
                }
                rowLabel(T("Cursor", "光标"));
                const char* const cursorsEn[] = {"block", "underline", "bar"};
                const char* const cursorsZh[] = {"方块", "下划线", "竖线"};
                const char* const* cursors = zh ? cursorsZh : cursorsEn;
                int shape = std::clamp(cfg->cursorShape - 1, 0, 2);
                if (ImGui::Combo("##cursor", &shape, cursors, 3)) {
                    cfg->cursorShape = shape + 1;
                }
                rowLabel(T("Cursor blink", "光标闪烁"));
                ImGui::Checkbox("##blink", &cfg->cursorBlink);
                rowLabel(T("Bell", "响铃"));
                const char* const bellsEn[] = {"visual", "audible", "off"};
                const char* const bellsZh[] = {"视觉", "声音", "关闭"};
                const char* const* bells = zh ? bellsZh : bellsEn;
                int bell = std::clamp(static_cast<int>(cfg->bell), 0, 2);
                if (ImGui::Combo("##bell", &bell, bells, 3)) {
                    cfg->bell = static_cast<BellMode>(bell);
                }
                ImGui::EndTabItem();
            }
            const std::string behaviorTab =
                    std::string(T("Behavior", "行为")) + "###behavior";
                if (ImGui::BeginTabItem(behaviorTab.c_str())) {
                rowLabel(T("Language", "语言"));
                const char* const languages[] = {"Auto", "中文", "English"};
                int langIndex = cfg->language == "zh"
                                    ? 1
                                    : (cfg->language == "en" ? 2 : 0);
                if (ImGui::Combo("##language", &langIndex, languages, 3)) {
                    static const char* const kValues[] = {"auto", "zh", "en"};
                    cfg->language = kValues[langIndex];
                }
                rowLabel(T("Hide on focus loss", "失焦时隐藏"));
                ImGui::Checkbox("##hide_focus", &cfg->hideOnFocusLoss);
                rowLabel(T("Hide delay (ms)", "隐藏延迟（毫秒）"));
                ImGui::SliderInt("##hide_delay", &cfg->hideDelayMs, 0, 2000);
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
                rowLabel(T("Show / hide", "显示 / 隐藏"));
                ImGui::InputText("##hotkey", hotkey, sizeof(hotkey));
                rowLabel(T("Open settings", "打开设置"));
                ImGui::InputText("##settings_key", keySettings,
                                 sizeof(keySettings));
                ImGui::SeparatorText(T("Scrolling", "滚动"));
                rowLabel(T("Scroll up", "向上滚动"));
                ImGui::InputText("##scroll_up", keyScrollUp,
                                 sizeof(keyScrollUp));
                rowLabel(T("Scroll down", "向下滚动"));
                ImGui::InputText("##scroll_down", keyScrollDown,
                                 sizeof(keyScrollDown));
                rowLabel(T("Page up", "向上翻页"));
                ImGui::InputText("##page_up", keyPageUp, sizeof(keyPageUp));
                rowLabel(T("Page down", "向下翻页"));
                ImGui::InputText("##page_down", keyPageDown,
                                 sizeof(keyPageDown));
                rowLabel(T("History top", "历史顶部"));
                ImGui::InputText("##scroll_top", keyScrollTop,
                                 sizeof(keyScrollTop));
                rowLabel(T("Live bottom", "实时底部"));
                ImGui::InputText("##scroll_bottom", keyScrollBottom,
                                 sizeof(keyScrollBottom));
                ImGui::SeparatorText(T("Clipboard", "剪贴板"));
                rowLabel(T("Copy", "复制"));
                ImGui::InputText("##copy", keyCopy, sizeof(keyCopy));
                rowLabel(T("Paste", "粘贴"));
                ImGui::InputText("##paste", keyPaste, sizeof(keyPaste));
                ImGui::SeparatorText(T("Tabs", "标签页"));
                rowLabel(T("New tab", "新建标签页"));
                ImGui::InputText("##new_tab", keyNewTab, sizeof(keyNewTab));
                rowLabel(T("Close tab", "关闭标签页"));
                ImGui::InputText("##close_tab", keyCloseTab,
                                 sizeof(keyCloseTab));
                rowLabel(T("Next tab", "下一个标签页"));
                ImGui::InputText("##next_tab", keyNextTab, sizeof(keyNextTab));
                rowLabel(T("Previous tab", "上一个标签页"));
                ImGui::InputText("##prev_tab", keyPrevTab, sizeof(keyPrevTab));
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
            const std::string problem = validate(*cfg, zh);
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
