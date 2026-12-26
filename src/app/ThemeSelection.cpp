#include "app/ThemeSelection.h"

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "app/ConfigSchema.h"
#include "core/Hotkey.h"
#include "core/HttpUrl.h"
#include "core/ThemeIO.h"
#include "core/Types.h"

namespace pt {

std::vector<ThemeChoice> themeChoices(const char* customLabel) {
    std::vector<ThemeChoice> choices;
    choices.reserve(static_cast<std::size_t>(themePresetCount()) + 1);
    choices.push_back(ThemeChoice{customLabel ? customLabel : "Custom", -1});
    for (int i = 0; i < themePresetCount(); ++i) {
        choices.push_back(ThemeChoice{themePresetName(i), i});
    }
    return choices;
}

int themeSelectedPreset(const Config& cfg) {
    // Matching only on colours would snap back to the preset right after the
    // user chose Custom with those same colours, so the stored name must be
    // the matched preset's slug as well.
    const int matched = matchThemePreset(cfg.theme);
    if (cfg.themeFile.empty() && !cfg.themeName.empty() && matched >= 0 &&
        cfg.themeName == themePresetSlug(matched)) {
        return matched;
    }
    return -1;
}

int themeSelection(const Config& cfg) { return themeSelectedPreset(cfg) + 1; }

void selectThemeChoice(Config* cfg, int preset) {
    if (!cfg) return;
    if (preset == -1) {
        // "Custom" keeps the colours currently shown but detaches them from a
        // preset/file. Config::diff emits the palette and the base colours
        // when name/file change, so a reload keeps exactly these colours
        // instead of falling back to a preset.
        cfg->themeName.clear();
        cfg->themeFile.clear();
        return;
    }
    if (preset < 0 || preset >= themePresetCount()) return;
    // A preset brings the full 16-colour palette; an external theme file would
    // otherwise override it again on the next reload.
    applyThemePreset(preset, &cfg->theme);
    cfg->themeName = themePresetSlug(preset);
    cfg->themeFile.clear();
}

bool canonicalizeThemeName(Config* cfg) {
    if (!cfg || cfg->themeName.empty()) return false;
    const std::string canonical = canonicalThemePresetSlug(cfg->themeName);
    if (canonical.empty() || canonical == cfg->themeName) return false;
    cfg->themeName = canonical;
    return true;
}

std::string validateSettings(const Config& cfg, bool chinese,
                             const std::string& configPath) {
    // Historical report order: terminal font, then UI font, then the
    // settings rows in panel order.
    if (!cfg.font.path.empty() && !std::filesystem::exists(cfg.font.path)) {
        return std::string(chinese ? "找不到字体文件：" : "Font file not found: ") +
               cfg.font.path;
    }
    if (!cfg.uiFont.path.empty() &&
        !std::filesystem::exists(cfg.uiFont.path)) {
        return std::string(chinese ? "找不到界面字体文件："
                                   : "UI font file not found: ") +
               cfg.uiFont.path;
    }
    // Panel order keeps the historical "hotkey, settings, scrolling, ..."
    // report order when several bindings are invalid.
    for (const ConfigKey* key : settingsKeys(SettingsTab::Shortcuts)) {
        if (key->widget != SettingsWidget::Hotkey) continue;
        const std::string* value = configStringField(cfg, *key);
        if (!value || value->empty()) continue;  // disabled
        HotkeySpec spec;
        std::string err;
        if (!parseHotkey(*value, &spec, &err)) {
            return std::string(chinese ? "快捷键 " : "keys.") + key->key +
                   ": " + err;
        }
    }

    // Theme checks are appended after the settings rows.
    if (!cfg.themeName.empty()) {
        const std::string canonical = canonicalThemePresetSlug(cfg.themeName);
        if (canonical.empty()) {
            return std::string(chinese ? "未知主题：" : "Unknown theme: ") +
                   cfg.themeName;
        }
    }
    if (!cfg.themeFile.empty()) {
        const std::string resolved =
            resolveConfigRelativePath(cfg.themeFile, configPath);
        if (!std::filesystem::exists(resolved)) {
            return std::string(chinese ? "找不到主题文件：" :
                                         "Theme file not found: ") +
                   resolved;
        }
        if (auto scheme = loadThemeFile(resolved); !scheme) {
            return std::string(chinese ? "主题文件 " : "Theme file ") +
                   resolved + (chinese ? "：" : ": ") +
                   scheme.error().message;
        }
    }
    if (!cfg.updateUrl.empty() && !isHttpsUrl(cfg.updateUrl)) {
        return chinese ? "更新地址必须使用 https://"
                       : "Update URL must use https://";
    }
    return {};
}

std::string validateSettings(Config* cfg, bool chinese,
                             const std::string& configPath) {
    if (!cfg) return {};
    canonicalizeThemeName(cfg);
    return validateSettings(*cfg, chinese, configPath);
}

}  // namespace pt
