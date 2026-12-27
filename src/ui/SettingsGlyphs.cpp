#include "ui/SettingsGlyphs.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <vector>

#include "core/UpdateUi.h"
#include "ui/SettingsCapabilities.h"

namespace pt {
namespace {

constexpr UpdateBilingualText kSettingsUiText[] = {
    {"Settings", "设置"},
    {"Search", "搜索设置"},
    {"Config file", "配置文件"},
    {"Done", "完成"},
    {"Search results", "搜索结果"},
    {"No matching settings", "没有找到匹配的设置"},
    {"Try a different keyword", "换个关键词试试"},
    {"Close (Esc)", "关闭 (Esc)"},
    {"popterm Settings", "popterm 设置"},
    {"System UI font (auto)", "系统界面字体（自动检测）"},
    {"System default (auto)", "系统默认（自动检测）"},
    {"Filter", "输入以筛选"},
    {" (custom)", "（自定义）"},
    {"No matching fonts", "没有匹配的字体"},
    {"Clear binding", "清除绑定"},
    {"Press keys… (Esc cancels)", "请按下组合键…（Esc 取消）"},
    {"Not set (click to set)", "未设置（点击设置）"},
    {"Custom", "自定义"},
    {"Font file not found: ", "找不到字体文件："},
    {"UI font file not found: ", "找不到界面字体文件："},
    {"keys.", "快捷键 "},
    {"Unknown theme: ", "未知主题："},
    {"Theme file not found: ", "找不到主题文件："},
    {"Theme file ", "主题文件 "},
    {"Save failed: ", "保存失败："},
    {"Update status", "更新状态"},
    {"Current version", "当前版本"},
    {"Last checked", "上次检查"},
    {"Never", "从未检查"},
    {"Check now", "立即检查"},
    {"Checking…", "检查中…"},
    {"Not checked yet", "尚未检查"},
    {"Up to date", "已是最新版本"},
    {"Update available: ", "有可用更新："},
    {"Check failed: ", "检查失败："},
    {"Open release page", "打开发布页"},
    {"Release notes", "更新说明"},
    {"Download and install", "下载并安装"},
    {"Downloading…", "下载中…"},
    {"Verifying…", "校验中…"},
    {"Installing…", "安装中…"},
    {"Install failed: ", "安装失败："},
    {"Install manually: ", "手动安装："},
    {"Shell integration", "Shell 集成"},
    {"Shell", "Shell"},
    {"Startup file", "启动文件"},
    {"Installed", "已安装"},
    {"Not installed", "尚未安装"},
    {"Install", "安装"},
    {"Reinstall", "重新安装"},
    {"This shell is not supported. Supported shells: bash, zsh, fish.",
     "暂不支持当前 shell，支持：bash、zsh、fish。"},
    {"New tabs pick it up; restart already-open shells.",
     "新标签页生效；已打开的 shell 需要重启。"},
    {"Cannot determine the shell startup file: HOME is not set.",
     "无法确定 shell 启动文件：未设置 HOME。"},
    {"Cannot determine the shell startup file: ZDOTDIR must be an "
     "absolute path.",
     "无法确定 shell 启动文件：ZDOTDIR 必须是绝对路径。"},
    {"Cannot determine the popterm config directory: HOME and "
     "XDG_CONFIG_HOME are not set.",
     "无法确定 popterm 配置目录：未设置 HOME 和 XDG_CONFIG_HOME。"},
};

static_assert(std::size(kSettingsUiText) ==
                  static_cast<std::size_t>(SettingsUiText::Count),
              "keep kSettingsUiText in SettingsUiText order");

constexpr UpdateBilingualText kGroupLabels[] = {
    {"", ""},
    {"General", "通用"},
    {"Terminal font", "终端字体"},
    {"UI font", "界面字体"},
    {"Theme", "主题"},
    {"Layout", "布局"},
    {"Placement", "位置与尺寸"},
    {"Animation", "动画"},
    {"Appearance", "外观"},
    {"Tab bar", "标签栏"},
    {"Display", "显示"},
    {"Input", "输入"},
    {"Command marks", "命令标记"},
    {"Clipboard", "剪贴板"},
    {"Notifications", "通知"},
    {"Scrolling", "滚动"},
    {"Tabs", "标签页"},
    {"Panes", "窗格"},
    {"Window", "窗口"},
    {"Updates", "更新"},
};

constexpr UpdateBilingualText kTabTitles[] = {
    {"", ""},
    {"Appearance", "外观"},
    {"Window", "窗口"},
    {"Terminal", "终端"},
    {"Behavior", "行为"},
    {"Shortcuts", "快捷键"},
    {"Updates", "更新"},
};

static_assert(std::size(kGroupLabels) ==
                  static_cast<std::size_t>(SettingsGroup::Update) + 1,
              "keep kGroupLabels in SettingsGroup order");
static_assert(std::size(kTabTitles) ==
                  static_cast<std::size_t>(SettingsTab::Count),
              "keep kTabTitles in SettingsTab order");

void appendText(std::string* out, const char* text) {
    if (!text || !*text) return;
    out->append(text);
    out->push_back('\n');
}

UpdateBilingualText bilingualFor(SettingsUiText id) {
    const auto index = static_cast<std::size_t>(id);
    if (index >= std::size(kSettingsUiText)) return {"", ""};
    return kSettingsUiText[index];
}

void appendCapabilityNotes(std::string* out, const SettingsCapabilities& caps) {
    for (const ConfigKey& key : configKeys()) {
        const SettingsRowGate gate = settingsRowGate(key, caps);
        appendText(out, gate.tooltipEn.c_str());
        appendText(out, gate.tooltipZh.c_str());
    }
}

void appendTextFile(std::string* out, std::string_view text) {
    out->append(text);
    out->push_back('\n');
}

}  // namespace

const char* settingsUiText(SettingsUiText id, bool chinese) {
    const UpdateBilingualText pair = bilingualFor(id);
    return chinese ? pair.zh : pair.en;
}

const char* settingsGroupLabel(SettingsGroup group, bool chinese) {
    const auto index = static_cast<std::size_t>(group);
    if (index >= std::size(kGroupLabels)) return nullptr;
    const UpdateBilingualText& pair = kGroupLabels[index];
    if (!pair.en || !*pair.en) return nullptr;
    return chinese ? pair.zh : pair.en;
}

const char* settingsTabTitle(SettingsTab tab, bool chinese) {
    const auto index = static_cast<std::size_t>(tab);
    if (index >= std::size(kTabTitles)) return "";
    const UpdateBilingualText& pair = kTabTitles[index];
    return chinese ? pair.zh : pair.en;
}

const std::string& settingsUiGlyphText() {
    static const std::string text = [] {
        std::string out;
        for (std::size_t i = 0; i < std::size(kSettingsUiText); ++i) {
            appendText(&out, kSettingsUiText[i].en);
            appendText(&out, kSettingsUiText[i].zh);
        }
        for (const UpdateBilingualText& pair : kGroupLabels) {
            appendText(&out, pair.en);
            appendText(&out, pair.zh);
        }
        for (const UpdateBilingualText& pair : kTabTitles) {
            appendText(&out, pair.en);
            appendText(&out, pair.zh);
        }
        for (const UpdateBilingualText& reason : kUpdateReasonTexts) {
            appendText(&out, reason.en);
            appendText(&out, reason.zh);
        }
        for (const UpdateBilingualText& error : kUpdateErrorTexts) {
            appendText(&out, error.en);
            appendText(&out, error.zh);
        }

        for (const ConfigKey& key : configKeys()) {
            appendText(&out, key.labelEn);
            appendText(&out, key.labelZh);
            appendText(&out, key.tooltipEn);
            appendText(&out, key.tooltipZh);
            for (int i = 0; i < key.enumCount; ++i) {
                appendText(&out, key.enumValues[i].labelEn);
                appendText(&out, key.enumValues[i].labelZh);
            }
        }

        SettingsCapabilities all(true);
        appendCapabilityNotes(&out, all);
        SettingsCapabilities none;
        none.alwaysOnTop = false;
        none.nativePlacement = false;
        none.windowChrome = false;
        none.windowAlpha = false;
        none.rendererWindowEffects = false;
        none.notifications = false;
        none.audibleBell = false;
        appendCapabilityNotes(&out, none);

        for (int i = 0; i < themePresetCount(); ++i) {
            appendText(&out, themePresetName(i));
            appendText(&out, themePresetSlug(i));
        }
        // Rendered for truncated labels and tooltips.
        appendTextFile(&out, "…");
        return out;
    }();
    return text;
}

const std::vector<std::uint32_t>& settingsUiGlyphCodepoints() {
    static const std::vector<std::uint32_t> codepoints = [] {
        std::vector<std::uint32_t> out;
        for (char32_t cp = 0x20; cp <= 0x7E; ++cp) {
            out.push_back(static_cast<std::uint32_t>(cp));
        }

        const std::string& text = settingsUiGlyphText();
        std::size_t i = 0;
        while (i < text.size()) {
            const unsigned char lead = static_cast<unsigned char>(text[i]);
            std::uint32_t cp = 0;
            std::size_t extra = 0;
            if (lead < 0x80) {
                cp = lead;
            } else if ((lead & 0xE0) == 0xC0) {
                cp = lead & 0x1Fu;
                extra = 1;
            } else if ((lead & 0xF0) == 0xE0) {
                cp = lead & 0x0Fu;
                extra = 2;
            } else if ((lead & 0xF8) == 0xF0) {
                cp = lead & 0x07u;
                extra = 3;
            } else {
                ++i;
                continue;
            }
            bool valid = i + extra < text.size();
            for (std::size_t j = 1; valid && j <= extra; ++j) {
                const unsigned char cont =
                    static_cast<unsigned char>(text[i + j]);
                if ((cont & 0xC0) != 0x80) {
                    valid = false;
                    break;
                }
                cp = (cp << 6) | (cont & 0x3Fu);
            }
            if (!valid) {
                ++i;
                continue;
            }
            i += extra + 1;
            if (cp < 0x20 || cp > 0xFFFF) continue;
            out.push_back(cp);
        }

        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    }();
    return codepoints;
}

bool settingsUiGlyphInRange(std::uint32_t codepoint) {
    const auto& codepoints = settingsUiGlyphCodepoints();
    return std::binary_search(codepoints.begin(), codepoints.end(), codepoint);
}

}  // namespace pt
