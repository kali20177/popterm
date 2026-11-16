#include "ui/SettingsWindow.h"

#include <imgui.h>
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
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "app/ConfigSchema.h"
#include "app/FontCatalog.h"
#include "app/ThemeSelection.h"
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
        case SettingsGroup::Panes:
            return chinese ? "窗格" : "Panes";
        case SettingsGroup::Window:
            return chinese ? "窗口" : "Window";
    }
    std::unreachable();
}

}  // namespace

struct SettingsWindow::Impl {
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    bool initialized = false;
    std::string status;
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

    // Candidate font families, scanned once per panel open, and the filter
    // text of the font dropdown.
    std::vector<FontRow> fontFiles;
    std::array<char, 128> fontFilter{};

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
        pendingClose = false;
        captureIndex = -1;
        capturedIndex = -1;
        capturedText.clear();
        fontFilter[0] = '\0';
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

    // Returns true when a user edit should be applied. Sliders and text
    // fields write into the draft every frame but only commit when editing
    // ends; checkboxes and dropdowns commit on the frame they change.
    bool drawRow(Config& cfg, const ConfigKey& key, bool chinese) {
        // The active theme-file row only exists while a file is in use.
        if (key.widget == SettingsWidget::ThemeFileInfo &&
            cfg.themeFile.empty()) {
            return false;
        }
        const char* label = chinese ? key.labelZh : key.labelEn;
        if (label) rowLabel(label);
        const std::string id = "##" + configKeyName(key);

        bool changed = false;
        switch (key.widget) {
            case SettingsWidget::Checkbox: {
                if (bool* value = configBoolField(cfg, key)) {
                    changed = ImGui::Checkbox(id.c_str(), value);
                }
                break;
            }
            case SettingsWidget::SliderInt: {
                if (int* value = configIntField(cfg, key)) {
                    ImGui::SliderInt(id.c_str(), value,
                                     static_cast<int>(key.uiMin),
                                     static_cast<int>(key.uiMax));
                    changed = ImGui::IsItemDeactivatedAfterEdit();
                }
                break;
            }
            case SettingsWidget::SliderFloat: {
                if (float* value = configFloatField(cfg, key)) {
                    ImGui::SliderFloat(id.c_str(), value,
                                       static_cast<float>(key.uiMin),
                                       static_cast<float>(key.uiMax), "%.2f");
                    changed = ImGui::IsItemDeactivatedAfterEdit();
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
                    changed = ImGui::IsItemDeactivatedAfterEdit();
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
                    changed = true;
                }
                break;
            }
            case SettingsWidget::Input: {
                std::array<char, 512>& value = buffer(key);
                ImGui::InputText(id.c_str(), value.data(), value.size());
                changed = ImGui::IsItemDeactivatedAfterEdit();
                break;
            }
            case SettingsWidget::Hotkey: {
                const int index = static_cast<int>(configKeyIndex(key));
                std::array<char, 512>& value = buffer(key);
                if (capturedIndex == index) {
                    copyTo(value.data(), value.size(), capturedText);
                    capturedIndex = -1;
                    capturedText.clear();
                    changed = true;
                }

                const bool capturing = captureIndex == index;
                std::string label;
                if (capturing) {
                    label = chinese ? "请按下组合键…（Esc 取消）"
                                    : "Press keys... (Esc cancels)";
                } else if (value[0] == '\0') {
                    label = chinese ? "未设置（点击设置）"
                                    : "Not set (click to set)";
                } else {
                    label = value.data();
                    HotkeySpec spec;
                    if (parseHotkey(value.data(), &spec, nullptr)) {
                        label = hotkeyToString(spec);
                    }
                }

                const ImGuiStyle& style = ImGui::GetStyle();
                const std::string clearLabel = chinese ? "清除" : "Clear";
                const float clearWidth =
                    ImGui::CalcTextSize(clearLabel.c_str()).x +
                    style.FramePadding.x * 2.0f;
                const float bindWidth =
                    std::max(80.0f, ImGui::GetContentRegionAvail().x -
                                        clearWidth - style.ItemSpacing.x);
                if (ImGui::Button(label.c_str(), ImVec2(bindWidth, 0)) &&
                    !capturing) {
                    captureIndex = index;
                }
                ImGui::SameLine();
                if (ImGui::Button(clearLabel.c_str())) {
                    value[0] = '\0';
                    captureIndex = -1;
                    changed = true;
                }
                break;
            }
            case SettingsWidget::FontPicker:
                changed = fontCombo(cfg, chinese);
                break;
            case SettingsWidget::ThemePicker:
                changed = themeCombo(&cfg, chinese ? "自定义" : "Custom");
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
        return changed;
    }

    bool drawTab(Config& cfg, SettingsTab tab, bool chinese) {
        bool changed = false;
        SettingsGroup group = SettingsGroup::None;
        for (const ConfigKey* key : settingsKeys(tab)) {
            if (key->group != group) {
                group = key->group;
                if (const char* label = groupLabel(group, chinese)) {
                    ImGui::SeparatorText(label);
                }
            }
            changed = drawRow(cfg, *key, chinese) || changed;
        }
        return changed;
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

    void scanFonts() {
        const std::vector<FontFamily> families = discoverFontFamilies();
        fontFiles.clear();
        fontFiles.reserve(families.size());
        for (const FontFamily& family : families) {
            fontFiles.push_back(FontRow{family.path, family.family,
                                        lowerAscii(family.family),
                                        lowerAscii(family.path)});
        }
        logInfo("settings: %zu font families discovered", fontFiles.size());
    }

    // Pinned rows stay visible while filtering; only the scanned families are
    // narrowed down.
    bool fontCombo(Config& cfg, bool chinese) {
        const char* defaultLabel =
            chinese ? "系统默认（自动检测）" : "System default (auto)";
        std::string preview = defaultLabel;
        std::string currentFamily;
        if (!cfg.font.path.empty()) {
            currentFamily = fontFamilyName(cfg.font.path);
            preview = currentFamily;
        }
        const std::string lowerCurrent = lowerAscii(currentFamily);

        bool changed = false;
        if (!ImGui::BeginCombo("##font.path", preview.c_str())) return false;

        if (ImGui::IsWindowAppearing()) {
            fontFilter[0] = '\0';
            // Put the caret in the filter so opening the list is enough to
            // narrow it down; the selected row stays reachable with the mouse.
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##font.filter",
                                 chinese ? "输入以筛选" : "Filter",
                                 fontFilter.data(), fontFilter.size());
        ImGui::Separator();

        auto row = [&](const std::string& label, const std::string& path,
                       bool selected) {
            ImGui::PushID(path.c_str());
            if (ImGui::Selectable(label.c_str(), selected) &&
                cfg.font.path != path) {
                cfg.font.path = path;
                changed = true;
            }
            if (!path.empty() && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", path.c_str());
            }
            ImGui::PopID();
        };

        row(defaultLabel, "", cfg.font.path.empty());

        // A family from outside the scanned folders (custom install, older
        // config) stays visible and selected instead of vanishing from the
        // list.
        bool currentScanned = false;
        if (!cfg.font.path.empty()) {
            for (const FontRow& entry : fontFiles) {
                if (entry.lowerFamily == lowerCurrent) {
                    currentScanned = true;
                    break;
                }
            }
        }
        if (!cfg.font.path.empty() && !currentScanned) {
            row(currentFamily + (chinese ? "（自定义）" : " (custom)"),
                cfg.font.path, true);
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
            row(entry.family, entry.path,
                lowerCurrent == entry.lowerFamily);
        }
        if (!needle.empty() && !matched) {
            ImGui::TextDisabled("%s",
                                chinese ? "没有匹配的字体"
                                        : "No matching fonts");
        }
        ImGui::EndCombo();
        return changed;
    }

    bool themeCombo(Config* cfg, const char* customLabel) {
        // The selection/apply rules live in app/ThemeSelection so the panel
        // and the tests share exactly one implementation.
        const std::vector<ThemeChoice> choices = themeChoices(customLabel);
        std::vector<const char*> items;
        items.reserve(choices.size());
        for (const ThemeChoice& choice : choices) {
            items.push_back(choice.label.c_str());
        }
        int selected = themeSelection(*cfg);
        if (!ImGui::Combo("##theme", &selected, items.data(),
                          static_cast<int>(items.size()))) {
            return false;
        }
        if (selected < 0 || selected >= static_cast<int>(choices.size())) {
            return false;
        }
        selectThemeChoice(cfg,
                          choices[static_cast<std::size_t>(selected)].preset);
        return true;
    }

    FrameResult draw(Config* cfg, const std::string& configPath) {
        applyStyle(cfg->theme);

        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImGui::GetBackgroundDrawList()->AddRectFilled(
            vp->Pos, ImVec2(vp->Pos.x + vp->Size.x, vp->Pos.y + vp->Size.y),
            IM_COL32(0, 0, 0, 110));

        const UiLanguage language = resolveUiLanguage(cfg->language);
        const bool zh = language == UiLanguage::Chinese;
        auto T = [zh](const char* en, const char* zhText) {
            return zh ? zhText : en;
        };

        // Movable and resizable so the terminal stays visible while a live
        // setting (especially font size) is adjusted. Position and size are
        // only forced when the window appears, so drags and resizes stick for
        // the rest of the open session.
        const ImVec2 size(std::min(vp->WorkSize.x - 32.0f, 600.0f),
                          std::min(vp->WorkSize.y - 32.0f, 520.0f));
        const ImVec2 minSize(
            std::min(480.0f, std::max(1.0f, vp->WorkSize.x - 32.0f)),
            std::min(300.0f, std::max(1.0f, vp->WorkSize.y - 32.0f)));
        ImGui::SetNextWindowPos(
            ImVec2(vp->WorkPos.x + (vp->WorkSize.x - size.x) * 0.5f,
                   vp->WorkPos.y + (vp->WorkSize.y - size.y) * 0.5f),
            ImGuiCond_Appearing);
        ImGui::SetNextWindowSize(size, ImGuiCond_Appearing);
        ImGui::SetNextWindowSizeConstraints(minSize,
                                            ImVec2(FLT_MAX, FLT_MAX));

        FrameResult result;
        const std::string title =
            std::string(T("popterm settings", "popterm 设置")) +
            "###popterm.settings";
        ImGui::Begin(title.c_str(), nullptr,
                     ImGuiWindowFlags_NoCollapse |
                         ImGuiWindowFlags_NoSavedSettings);

        ImGui::TextUnformatted(T("Settings", "设置"));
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
                result.changed = drawTab(*cfg, SettingsTab::Appearance, zh);
                ImGui::EndTabItem();
            }
            const std::string windowTab =
                std::string(T("Window", "窗口")) + "###window";
            if (ImGui::BeginTabItem(windowTab.c_str())) {
                result.changed =
                    drawTab(*cfg, SettingsTab::Window, zh) || result.changed;
                ImGui::EndTabItem();
            }
            const std::string terminalTab =
                std::string(T("Terminal", "终端")) + "###terminal";
            if (ImGui::BeginTabItem(terminalTab.c_str())) {
                result.changed =
                    drawTab(*cfg, SettingsTab::Terminal, zh) || result.changed;
                ImGui::EndTabItem();
            }
            const std::string behaviorTab =
                std::string(T("Behavior", "行为")) + "###behavior";
            if (ImGui::BeginTabItem(behaviorTab.c_str())) {
                result.changed =
                    drawTab(*cfg, SettingsTab::Behavior, zh) || result.changed;
                ImGui::EndTabItem();
            }
            const std::string shortcutsTab =
                std::string(T("Shortcuts", "快捷键")) + "###shortcuts";
            if (ImGui::BeginTabItem(shortcutsTab.c_str())) {
                ImGui::TextDisabled(
                    "%s", T("Click a field, then press the combination. "
                            "Esc cancels; Clear disables.",
                            "点击字段后按下组合键；Esc 取消；清除表示禁用。"));
                ImGui::Spacing();
                result.changed =
                    drawTab(*cfg, SettingsTab::Shortcuts, zh) || result.changed;
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();

        ImGui::Separator();
        if (!status.empty()) {
            ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.45f, 1.0f), "%s",
                               status.c_str());
            ImGui::SameLine();
        }
        const float closeWidth = 88.0f;
        ImGui::SetCursorPosX(
            std::max(ImGui::GetCursorPosX(),
                     ImGui::GetWindowWidth() - closeWidth -
                         ImGui::GetStyle().WindowPadding.x));
        if (ImGui::Button(T("Close", "关闭"), ImVec2(closeWidth, 0))) {
            result.close = true;
        }

        // Latched in processEvent() so an active InputText cannot swallow it.
        // An open combo popup consumes the first Esc itself, so the panel only
        // closes on the next one.
        if (pendingClose) {
            pendingClose = false;
            result.close = true;
        }

        writeBack(cfg);
        ImGui::End();
        return result;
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
    impl_->scanFonts();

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

SettingsWindow::FrameResult SettingsWindow::frame(
    Config* draft, const std::string& configPath) {
    if (!impl_ || !impl_->initialized || !draft) return FrameResult{};

    ImGui_ImplSDL3_NewFrame();
    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui::NewFrame();

    const FrameResult result = impl_->draw(draft, configPath);
    ImGui::Render();
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(),
                                          impl_->renderer);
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
