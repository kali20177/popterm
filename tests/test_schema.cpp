// Config schema + shared TOML scanner.
//
// These checks are table-driven: adding a key to ConfigSchema.h must make the
// round-trip, invalid-value and defaults tests cover it without editing this
// file.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/Config.h"
#include "app/ConfigSchema.h"
#include "core/Toml.h"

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

void writeAll(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

// Config::load returns Result<ConfigLoadResult>; this keeps the table-driven
// tests reading a Config and turns an unexpected failure into a test failure.
Config loadConfig(const std::string& path, std::string* warnings = nullptr) {
    auto loaded = Config::load(path);
    if (!loaded) {
        std::fprintf(stderr, "Config::load(%s) failed: %s\n", path.c_str(),
                     loaded.error().message.c_str());
        ++gFailures;
        return Config{};
    }
    if (warnings) *warnings = loaded->warnings;
    return std::move(loaded->config);
}

bool hasKey(const std::vector<std::pair<std::string, std::string>>& updates,
            const std::string& key) {
    for (const auto& [name, value] : updates) {
        if (name == key) return true;
    }
    return false;
}

std::string quote(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

// A valid, non-default TOML value for one descriptor. Used to perturb exactly
// one field before the diff -> patch -> load round-trip.
std::string validRaw(const ConfigKey& key) {
    switch (key.kind) {
        case ConfigValueKind::String:
            if (key.special == ConfigSpecial::ThemeName) return "\"nord\"";
            if (key.special == ConfigSpecial::Language) return "\"zh\"";
            if (key.special == ConfigSpecial::UpdateUrl) {
                return "\"https://example.invalid/update.json\"";
            }
            return "\"schema-test\"";
        case ConfigValueKind::Int: {
            const long long value = static_cast<long long>(
                (key.minValue + key.maxValue) / 2.0);
            return std::to_string(value);
        }
        case ConfigValueKind::Float: {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%g",
                          (key.minValue + key.maxValue) / 2.0);
            return buf;
        }
        case ConfigValueKind::Bool:
            return key.defaultValueText() == "true" ? "false" : "true";
        case ConfigValueKind::Enum: {
            const int current = key.enumGet(defaultConfig());
            for (int i = 0; i < key.enumCount; ++i) {
                if (key.enumValues[i].value != current) {
                    return quote(key.enumValues[i].name);
                }
            }
            return quote(key.enumValues[0].name);
        }
        case ConfigValueKind::Color:
            return "\"#123456\"";
        case ConfigValueKind::ColorArray: {
            std::string out = "[";
            for (int i = 0; i < 16; ++i) {
                if (i != 0) out += ", ";
                char color[16];
                std::snprintf(color, sizeof(color), "\"#%02x2030\"",
                              static_cast<unsigned>(0x10 + i));
                out += color;
            }
            out += "]";
            return out;
        }
    }
    std::unreachable();
}

std::string invalidRaw(const ConfigKey& key) {
    switch (key.kind) {
        case ConfigValueKind::String:
            return "123";  // not quoted
        case ConfigValueKind::Int:
            return "not-an-int";
        case ConfigValueKind::Float:
            return "not-a-number";
        case ConfigValueKind::Bool:
            return "maybe";
        case ConfigValueKind::Enum:
            return "\"not-a-choice\"";
        case ConfigValueKind::Color:
            return "\"#zzzzzz\"";
        case ConfigValueKind::ColorArray:
            return "[\"#ffffff\", \"not-a-colour\"]";
    }
    std::unreachable();
}

Config changedFor(const Config& base, const ConfigKey& key,
                  const std::string& themePath) {
    Config changed = base;
    if (key.special == ConfigSpecial::ThemeFile) {
        changed.themeFile = themePath;
        return changed;
    }
    std::string err;
    if (!applyConfigValue(changed, key, validRaw(key), false, &err)) {
        std::fprintf(stderr, "applyConfigValue(%s): %s\n",
                     configKeyName(key).c_str(), err.c_str());
        ++gFailures;
    }
    return changed;
}

void testTableShape() {
    const auto keys = configKeys();
    CHECK(std::size(keys) == 100);
    for (std::size_t i = 0; i < keys.size(); ++i) {
        CHECK(keys[i].section != nullptr && *keys[i].section != '\0');
        CHECK(keys[i].key != nullptr && *keys[i].key != '\0');
        const std::string name = configKeyName(keys[i]);
        CHECK(findConfigKey(name) == &keys[i]);
        CHECK(findConfigKey(keys[i].section, keys[i].key) == &keys[i]);
        CHECK(!keys[i].defaultValueText().empty());

        // Names are unique: patchFile/section lookup depends on it.
        for (std::size_t j = 0; j < i; ++j) {
            if (configKeyName(keys[j]) == name) {
                std::fprintf(stderr, "duplicate config key %s\n",
                             name.c_str());
                ++gFailures;
            }
        }
    }

    // The schema version is a real, loadable key, but compatibility metadata
    // rather than a setting: hidden from the panel and defaulting to the
    // current version.
    const ConfigKey* version = findConfigKey("app", "config_version");
    CHECK(version != nullptr);
    if (version) {
        CHECK(version->kind == ConfigValueKind::Int);
        CHECK(version->defaultValueText() == "1");
        CHECK(version->widget == SettingsWidget::None);
        CHECK(version->tab == SettingsTab::None);
        CHECK(version->emitInDiff);
        CHECK(version->deprecatedSince == 0);
    }
}

// Every descriptor round-trips through diff -> patchFile -> load.
void testRoundTrips() {
    const std::string themePath = "/tmp/popterm-schema-theme.toml";
    writeAll(themePath,
             "[colors.primary]\n"
             "background = \"#123456\"\n"
             "foreground = \"#abcdef\"\n");
    const std::string path = "/tmp/popterm-schema-roundtrip.toml";
    const ConfigKey* const versionKey = findConfigKey("app", "config_version");
    CHECK(versionKey != nullptr);

    for (const ConfigKey& key : configKeys()) {
        // app.config_version is compatibility metadata, not a setting: a value
        // above kConfigVersion warns and a legacy 0 is migrated on load, so it
        // has no plain diff/patch round-trip. test_config.cpp covers it.
        if (&key == versionKey) continue;

        Config base;
        base.theme = makeDefaultTheme();
        const Config changed = changedFor(base, key, themePath);
        const std::string name = configKeyName(key);

        if (!key.emitInDiff) {
            // Load-only alias: [colors.*] blocks are not emitted by diff, so
            // exercise the descriptor's own spelling instead.
            writeAll(path, "[" + std::string(key.section) + "]\n" + key.key +
                               " = " + validRaw(key) + "\n");
            std::string err;
            const Config loaded = loadConfig(path, &err);
            if (!err.empty()) {
                std::fprintf(stderr, "%s: alias load: %s\n", name.c_str(),
                             err.c_str());
                ++gFailures;
            }
            CHECK(configValueEquals(loaded, changed, key));
            continue;
        }

        const auto updates = changed.diff(base);
        if (!hasKey(updates, name)) {
            std::fprintf(stderr, "%s: missing from diff\n", name.c_str());
            ++gFailures;
            continue;
        }

        std::remove(path.c_str());
        std::string err;
        auto patchResult = Config::patchFile(path, updates);
        const bool patched = patchResult.has_value();
        CHECK(patched);
        if (!patched) {
            std::fprintf(stderr, "%s: patch: %s\n", name.c_str(),
                         patchResult.error().message.c_str());
            continue;
        }
        const Config loaded = loadConfig(path, &err);
        if (!err.empty()) {
            std::fprintf(stderr, "%s: reload: %s\n", name.c_str(),
                         err.c_str());
            ++gFailures;
        }
        CHECK(configValueEquals(loaded, changed, key));
    }

    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
    std::remove(themePath.c_str());
}

// Defaults are one object (Config{}), never a second list of literals.
void testDefaults() {
    const Config& defaults = defaultConfig();
    const Config blank{};
    for (const ConfigKey& key : configKeys()) {
        CHECK(configValueEquals(defaults, blank, key));
    }

    // The default of every key is itself loadable and reproduces the value.
    for (const ConfigKey& key : configKeys()) {
        if (key.kind == ConfigValueKind::ColorArray || !key.emitInDiff) {
            // Config{} has no cube and its palette slots are symbolic zeroes;
            // load() derives the real palette from makeDefaultTheme(). The
            // [colors.*] aliases target those symbolic slots, so their text
            // form is not a lossless default either.
            continue;
        }
        Config cfg = defaultConfig();
        std::string err;
        const bool ok =
            applyConfigValue(cfg, key, key.defaultValueText(), false, &err);
        CHECK(ok);
        if (!ok) {
            std::fprintf(stderr, "%s default load: %s\n",
                         configKeyName(key).c_str(), err.c_str());
        }
        CHECK(configValueEquals(cfg, defaultConfig(), key));
    }

    CHECK(defaultConfig().font.px == Config{}.font.px);
    CHECK(defaultConfig().window.widthPx == Config{}.window.widthPx);
    CHECK(defaultConfig().keyCopy == Config{}.keyCopy);
#if defined(__APPLE__)
    CHECK(defaultConfig().hotkey == "super+grave");
    CHECK(defaultConfig().keySearch == "super+f");
    CHECK(defaultConfig().keyClearScreen == "super+k");
    CHECK(defaultConfig().keyToggleZoom == "super+ctrl+m");
    CHECK(defaultConfig().keyMinimizeWindow == "super+m");
    CHECK(defaultConfig().keyHideWindow == "super+h");
    CHECK(defaultConfig().keyQuitApp == "super+q");
#else
    CHECK(defaultConfig().hotkey == "ctrl+alt+grave");
    CHECK(defaultConfig().keySearch == "ctrl+shift+f");
    CHECK(defaultConfig().keyClearScreen == "ctrl+shift+k");
    CHECK(defaultConfig().keyToggleZoom == "ctrl+alt+f10");
    CHECK(defaultConfig().keyMinimizeWindow == "alt+f9");
    CHECK(defaultConfig().keyHideWindow.empty());
    CHECK(defaultConfig().keyQuitApp == "ctrl+shift+q");
#endif
    CHECK(defaultConfig().themeName == "catppuccin-mocha");
    CHECK(findConfigKey("font.size")->defaultValueText() == "14");
    CHECK(findConfigKey("ui_font.size")->defaultValueText() == "17");
    CHECK(findConfigKey("window.width")->defaultValueText() == "1000");
    CHECK(findConfigKey("term.bell")->defaultValueText() == "\"visual\"");
}

// An invalid value for each kind reports an error and leaves the default.
void testInvalidValues() {
    const std::string path = "/tmp/popterm-schema-invalid.toml";
    const Config baseline = loadConfig("", nullptr);

    for (const ConfigKey& key : configKeys()) {
        const std::string name = configKeyName(key);
        writeAll(path, "[" + std::string(key.section) + "]\n" + key.key +
                           " = " + invalidRaw(key) + "\n");
        std::string err;
        const Config loaded = loadConfig(path, &err);
        if (err.empty()) {
            std::fprintf(stderr, "%s: expected an error\n", name.c_str());
            ++gFailures;
        }
        if (!contains(err, name)) {
            std::fprintf(stderr, "%s: error lacks key name: %s\n",
                         name.c_str(), err.c_str());
            ++gFailures;
        }
        CHECK(configValueEquals(loaded, baseline, key));
    }

    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// Every editable member must be reachable by a descriptor. The simple member
// pointers are checked at compile time in ConfigSchema.cpp; enum hooks,
// colours and the palette need runtime checks.
void testCompleteness() {
    Config base;
    base.theme = makeDefaultTheme();

    auto diffHas = [&base](const char* name, auto mutate) {
        Config changed = base;
        mutate(changed);
        const auto diff = changed.diff(base);
        if (!hasKey(diff, name)) {
            std::fprintf(stderr, "member not reachable: %s\n", name);
            ++gFailures;
        }
    };

    // Mutate away from whatever the default is, so the check survives a
    // default-placement change.
    diffHas("window.placement", [](Config& c) {
        c.window.placement = c.window.placement == PlacementMode::Center
                                 ? PlacementMode::DropDownTop
                                 : PlacementMode::Center;
    });
    diffHas("window.ease",
            [](Config& c) { c.window.animation.ease = Ease::OutBack; });
    diffHas("window.animation", [](Config& c) {
        c.window.animation.style = AnimationStyle::Wipe;
    });
    diffHas("term.cursor_style", [](Config& c) { c.cursorShape = 3; });
    diffHas("term.bell", [](Config& c) { c.bell = BellMode::Audible; });
    diffHas("theme.background",
            [](Config& c) { c.theme.defaultBg = Color::rgb(1, 2, 3); });
    diffHas("theme.foreground",
            [](Config& c) { c.theme.defaultFg = Color::rgb(1, 2, 3); });
    diffHas("theme.cursor",
            [](Config& c) { c.theme.cursor = Color::rgb(1, 2, 3); });
    diffHas("theme.selection",
            [](Config& c) { c.theme.selection = Color::rgb(1, 2, 3); });
    diffHas("theme.palette",
            [](Config& c) { c.theme.palette[0] = Color::rgb(1, 2, 3); });
    diffHas("theme.name", [](Config& c) { c.themeName = "nord"; });
    diffHas("theme.file", [](Config& c) { c.themeFile = "/tmp/x.toml"; });

    // A settings row exists for every panel key, and its labels are present.
    for (const ConfigKey& key : configKeys()) {
        if (key.widget == SettingsWidget::None) continue;
        CHECK(key.tab != SettingsTab::None);
        CHECK(key.panelOrder >= 0);
        CHECK(key.labelEn != nullptr);
        CHECK(key.labelZh != nullptr);
    }
    CHECK(settingsKeys(SettingsTab::Appearance).size() == 8);
    CHECK(settingsKeys(SettingsTab::Window).size() == 12);
#if defined(__APPLE__)
    CHECK(settingsKeys(SettingsTab::Terminal).size() == 9);
#else
    // input.mac_option_as_meta is macOS-only in the panel.
    CHECK(settingsKeys(SettingsTab::Terminal).size() == 8);
#endif
    CHECK(settingsKeys(SettingsTab::Behavior).size() == 3);
    CHECK(settingsKeys(SettingsTab::Shortcuts).size() == 34);
    CHECK(settingsKeys(SettingsTab::Update).size() == 2);
}

// The marker-rail switch rides the standard table: one Bool row, Terminal-tab
// checkbox, default true. Pinned here so a table edit cannot move or rekindle
// it silently.
void testRailShowRow() {
    const ConfigKey* key = findConfigKey("rail", "show");
    CHECK(key != nullptr);
    if (!key) return;
    CHECK(key->kind == ConfigValueKind::Bool);
    CHECK(key->boolField == &Config::railShow);
    CHECK(key->defaultValueText() == "true");
    CHECK(key->emitInDiff);
    CHECK(key->deprecatedSince == 0);
    CHECK(key->widget == SettingsWidget::Checkbox);
    CHECK(key->tab == SettingsTab::Terminal);
    CHECK(key->panelOrder == 5);
    CHECK(key->labelEn != nullptr && key->labelZh != nullptr);

    // Loading the spelling flips the member; a bad value leaves it alone.
    const std::string path = "/tmp/popterm-schema-rail-show.toml";
    writeAll(path, "[rail]\nshow = false\n");
    const Config off = loadConfig(path, nullptr);
    CHECK(off.railShow == false);
    writeAll(path, "[rail]\nshow = \"maybe\"\n");
    std::string err;
    const Config bad = loadConfig(path, &err);
    CHECK(!err.empty());
    CHECK(bad.railShow == true);
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// [term] osc52 is one enum row: default write, Terminal-tab combo late in the
// tab. All three spellings load; an unknown value keeps the default.
void testOsc52Row() {
    const ConfigKey* key = findConfigKey("term", "osc52");
    CHECK(key != nullptr);
    if (!key) return;
    CHECK(key->kind == ConfigValueKind::Enum);
    CHECK(key->enumCount == 3);
    CHECK(key->defaultValueText() == "\"write\"");
    CHECK(key->emitInDiff);
    CHECK(key->deprecatedSince == 0);
    CHECK(key->widget == SettingsWidget::Combo);
    CHECK(key->tab == SettingsTab::Terminal);
    CHECK(key->panelOrder == 6);
    CHECK(key->labelEn != nullptr && key->labelZh != nullptr);
    CHECK(key->tooltipEn != nullptr && key->tooltipZh != nullptr);

    const std::string path = "/tmp/popterm-schema-osc52.toml";
    writeAll(path, "[term]\nosc52 = \"off\"\n");
    CHECK(loadConfig(path, nullptr).osc52 == Osc52Mode::Off);
    writeAll(path, "[term]\nosc52 = \"read-write\"\n");
    CHECK(loadConfig(path, nullptr).osc52 == Osc52Mode::ReadWrite);
    writeAll(path, "[term]\nosc52 = \"sometimes\"\n");
    std::string err;
    const Config bad = loadConfig(path, &err);
    CHECK(!err.empty());
    CHECK(bad.osc52 == Osc52Mode::Write);
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// [term] copy_on_select is one Bool row: default off, Terminal-tab checkbox
// after the OSC 52 row. The loader and the panel share this descriptor.
void testCopyOnSelectRow() {
    const ConfigKey* key = findConfigKey("term", "copy_on_select");
    CHECK(key != nullptr);
    if (!key) return;
    CHECK(key->kind == ConfigValueKind::Bool);
    CHECK(key->boolField == &Config::copyOnSelect);
    CHECK(key->defaultValueText() == "false");
    CHECK(key->emitInDiff);
    CHECK(key->deprecatedSince == 0);
    CHECK(key->widget == SettingsWidget::Checkbox);
    CHECK(key->tab == SettingsTab::Terminal);
    CHECK(key->panelOrder == 7);
    CHECK(key->labelEn != nullptr && key->labelZh != nullptr);
    CHECK(key->tooltipEn != nullptr && key->tooltipZh != nullptr);

    // Loading the spelling flips the member; a bad value leaves it alone.
    const std::string path = "/tmp/popterm-schema-copy-on-select.toml";
    writeAll(path, "[term]\ncopy_on_select = true\n");
    CHECK(loadConfig(path, nullptr).copyOnSelect == true);
    writeAll(path, "[term]\ncopy_on_select = \"sometimes\"\n");
    std::string err;
    const Config bad = loadConfig(path, &err);
    CHECK(!err.empty());
    CHECK(bad.copyOnSelect == false);
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// [term] notifications is one Bool row: default on, Terminal-tab checkbox at
// the end of the tab. Old config files without the key keep the enabled
// default, which is what makes the new behaviour opt-out.
void testNotificationsRow() {
    const ConfigKey* key = findConfigKey("term", "notifications");
    CHECK(key != nullptr);
    if (!key) return;
    CHECK(key->kind == ConfigValueKind::Bool);
    CHECK(key->boolField == &Config::notifications);
    CHECK(key->defaultValueText() == "true");
    CHECK(key->emitInDiff);
    CHECK(key->deprecatedSince == 0);
    CHECK(key->widget == SettingsWidget::Checkbox);
    CHECK(key->tab == SettingsTab::Terminal);
    CHECK(key->panelOrder == 8);
    CHECK(key->labelEn != nullptr && key->labelZh != nullptr);
    CHECK(key->tooltipEn != nullptr && key->tooltipZh != nullptr);
    // The tooltip promises the in-app fallback, not a platform flash alone.
    CHECK(contains(key->tooltipEn, "attention border"));
    CHECK(contains(key->tooltipEn, "Off silences"));
    CHECK(contains(key->tooltipZh, "提醒边框"));
    CHECK(contains(key->tooltipZh, "完全静默"));

    // Bell is one enum row with bilingual tooltips describing visual/audible
    // and the visible fallback when no audible path exists.
    const ConfigKey* bell = findConfigKey("term", "bell");
    CHECK(bell != nullptr);
    if (bell) {
        CHECK(bell->widget == SettingsWidget::Combo);
        CHECK(bell->tooltipEn != nullptr && bell->tooltipZh != nullptr);
        CHECK(contains(bell->tooltipEn, "attention border"));
        CHECK(contains(bell->tooltipEn, "audible"));
        CHECK(contains(bell->tooltipZh, "提醒边框"));
        CHECK(contains(bell->tooltipZh, "系统提示音"));
    }

    // Loading the spelling flips the member; a bad value leaves it alone.
    const std::string path = "/tmp/popterm-schema-notifications.toml";
    writeAll(path, "[term]\nnotifications = false\n");
    CHECK(loadConfig(path, nullptr).notifications == false);
    writeAll(path, "[term]\nnotifications = \"sometimes\"\n");
    std::string err;
    const Config bad = loadConfig(path, &err);
    CHECK(!err.empty());
    CHECK(bad.notifications == true);
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// Rows whose behavior depends on where/when they apply carry bilingual labels
// and tooltips: width/height are next-launch only, and tabs.show explains the
// removed drag handle and gear plus the alternative settings entries.
void testCapabilityRowText() {
    const ConfigKey* width = findConfigKey("window.width");
    const ConfigKey* height = findConfigKey("window.height");
    const ConfigKey* tabsShow = findConfigKey("tabs.show");
    CHECK(width && height && tabsShow);
    if (!width || !height || !tabsShow) return;
    CHECK(contains(width->labelEn, "next launch"));
    CHECK(contains(width->labelZh, "下次启动生效"));
    CHECK(contains(height->labelEn, "next launch"));
    CHECK(contains(height->labelZh, "下次启动生效"));
    CHECK(width->tooltipEn != nullptr && width->tooltipZh != nullptr);
    CHECK(height->tooltipEn != nullptr && height->tooltipZh != nullptr);
    CHECK(contains(width->tooltipEn, "startup"));
    CHECK(contains(width->tooltipZh, "启动"));
    CHECK(contains(height->tooltipEn, "current window"));
    CHECK(contains(height->tooltipZh, "当前窗口"));

    CHECK(tabsShow->tooltipEn != nullptr && tabsShow->tooltipZh != nullptr);
    CHECK(contains(tabsShow->tooltipEn, "gear"));
    CHECK(contains(tabsShow->tooltipEn, "drag handle"));
    CHECK(contains(tabsShow->tooltipEn, "popterm --settings"));
    CHECK(contains(tabsShow->tooltipZh, "齿轮"));
    CHECK(contains(tabsShow->tooltipZh, "拖动手柄"));
    CHECK(contains(tabsShow->tooltipZh, "popterm --settings"));

    for (const char* name :
         {"window.placement", "window.always_on_top", "window.shadow",
          "window.corner_radius", "window.opacity"}) {
        const ConfigKey* key = findConfigKey(name);
        CHECK(key != nullptr);
        if (!key) continue;
        CHECK(key->tooltipEn != nullptr && key->tooltipZh != nullptr);
        CHECK(key->tooltipEn[0] != '\0' && key->tooltipZh[0] != '\0');
    }
}

// The three font-zoom bindings are ordinary Shortcuts rows at the end of the
// tab. Their defaults are platform-specific; load/diff still accept them on
// both hosts so one config file stays portable.
void testFontZoomRows() {
    struct Row {
        const char* name;
        std::string Config::*member;
        int panelOrder;
        const char* appleDefault;
        const char* otherDefault;
    };
    const Row rows[] = {
        {"keys.font_zoom_in", &Config::keyFontZoomIn, 31, "super+equal",
         "ctrl+shift+equal"},
        {"keys.font_zoom_out", &Config::keyFontZoomOut, 32, "super+minus",
         "ctrl+shift+minus"},
        {"keys.font_zoom_reset", &Config::keyFontZoomReset, 33, "super+0",
         "ctrl+shift+0"},
    };
    for (const Row& row : rows) {
        const ConfigKey* key = findConfigKey(row.name);
        CHECK(key != nullptr);
        if (!key) continue;
        CHECK(key->kind == ConfigValueKind::String);
        CHECK(key->stringField == row.member);
        CHECK(key->widget == SettingsWidget::Hotkey);
        CHECK(key->tab == SettingsTab::Shortcuts);
        CHECK(key->group == SettingsGroup::General);
        CHECK(key->panelOrder == row.panelOrder);
        CHECK(key->emitInDiff);
        CHECK(key->deprecatedSince == 0);
        CHECK(key->labelEn != nullptr && key->labelZh != nullptr);
        CHECK(key->tooltipEn != nullptr && key->tooltipZh != nullptr);
        CHECK(key->defaultValueText() ==
              quote(defaultConfig().*(row.member)));
        CHECK(defaultConfig().*(row.member) ==
#if defined(__APPLE__)
              row.appleDefault
#else
              row.otherDefault
#endif
        );
    }

    // The row loads and diffs on both hosts, and an empty value disables it.
    const std::string path = "/tmp/popterm-schema-font-zoom.toml";
    writeAll(path,
             "[keys]\nfont_zoom_in = \"f11\"\nfont_zoom_out = \"\"\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.keyFontZoomIn == "f11");
    CHECK(cfg.keyFontZoomOut.empty());
    CHECK(cfg.keyFontZoomReset == defaultConfig().keyFontZoomReset);
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// toggle_pane_zoom is the last Panes-group Shortcut: default alt+shift+z on
// both hosts, loadable and diffable like the other chords. The zoom state
// itself is session state, so the key never appears in a config save unless
// the user changed the chord.
void testPaneZoomRow() {
    const ConfigKey* key = findConfigKey("keys.toggle_pane_zoom");
    CHECK(key != nullptr);
    if (!key) return;
    CHECK(key->kind == ConfigValueKind::String);
    CHECK(key->stringField == &Config::keyTogglePaneZoom);
    CHECK(key->defaultValueText() == "\"alt+shift+z\"");
    CHECK(defaultConfig().keyTogglePaneZoom == "alt+shift+z");
    CHECK(key->emitInDiff);
    CHECK(key->deprecatedSince == 0);
    CHECK(key->widget == SettingsWidget::Hotkey);
    CHECK(key->tab == SettingsTab::Shortcuts);
    CHECK(key->group == SettingsGroup::Panes);
    CHECK(key->panelOrder == 25);
    CHECK(key->labelEn != nullptr && key->labelZh != nullptr);
    CHECK(key->tooltipEn != nullptr && key->tooltipZh != nullptr);

    // Loading the spelling changes the member; a quote-less number is
    // rejected and the default stays.
    const std::string path = "/tmp/popterm-schema-pane-zoom.toml";
    writeAll(path, "[keys]\ntoggle_pane_zoom = \"ctrl+alt+z\"\n");
    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.keyTogglePaneZoom == "ctrl+alt+z");
    writeAll(path, "[keys]\ntoggle_pane_zoom = 123\n");
    std::string badErr;
    const Config bad = loadConfig(path, &badErr);
    CHECK(!badErr.empty());
    CHECK(bad.keyTogglePaneZoom == "alt+shift+z");
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// The macOS Option switch is one Bool row: default off, Terminal-tab checkbox
// right after the bell row, shown only on macOS. The key still loads on every
// host, because a shared config must round-trip on Linux too.
void testMacOptionAsMetaRow() {
    const ConfigKey* key = findConfigKey("input", "mac_option_as_meta");
    CHECK(key != nullptr);
    if (!key) return;
    CHECK(key->kind == ConfigValueKind::Bool);
    CHECK(key->boolField == &Config::macOptionAsMeta);
    CHECK(key->defaultValueText() == "false");
    CHECK(key->emitInDiff);
    CHECK(key->deprecatedSince == 0);
    CHECK(key->widget == SettingsWidget::Checkbox);
    CHECK(key->tab == SettingsTab::Terminal);
    CHECK(key->panelOrder == 4);
    CHECK(key->macOnly);
    CHECK(key->labelEn != nullptr && key->labelZh != nullptr);
    CHECK(key->tooltipEn != nullptr && key->tooltipZh != nullptr);

    auto panelHas = [](const char* name) {
        for (const ConfigKey* row : settingsKeys(SettingsTab::Terminal)) {
            if (configKeyName(*row) == name) return true;
        }
        return false;
    };
#if defined(__APPLE__)
    CHECK(panelHas("input.mac_option_as_meta"));
#else
    CHECK(!panelHas("input.mac_option_as_meta"));
#endif

    // Loading the spelling flips the member; a bad value leaves it alone.
    const std::string path = "/tmp/popterm-schema-mac-option.toml";
    writeAll(path, "[input]\nmac_option_as_meta = true\n");
    const Config on = loadConfig(path, nullptr);
    CHECK(on.macOptionAsMeta == true);
    writeAll(path, "[input]\nmac_option_as_meta = \"maybe\"\n");
    std::string err;
    const Config bad = loadConfig(path, &err);
    CHECK(!err.empty());
    CHECK(bad.macOptionAsMeta == false);
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// The animation style is one enum row: default auto, Window-tab combo, right
// after Animate. Pinned so a table edit cannot silently move it.
void testAnimationRow() {
    const ConfigKey* key = findConfigKey("window", "animation");
    CHECK(key != nullptr);
    if (!key) return;
    CHECK(key->kind == ConfigValueKind::Enum);
    CHECK(key->defaultValueText() == "\"auto\"");
    CHECK(key->enumCount == 6);
    CHECK(key->widget == SettingsWidget::Combo);
    CHECK(key->tab == SettingsTab::Window);
    CHECK(key->panelOrder == 4);
    CHECK(key->labelEn != nullptr && key->labelZh != nullptr);

    const std::string path = "/tmp/popterm-schema-animation.toml";
    writeAll(path, "[window]\nanimation = \"wipe\"\n");
    const Config wipe = loadConfig(path, nullptr);
    CHECK(wipe.window.animation.style == AnimationStyle::Wipe);
    writeAll(path, "[window]\nanimation = \"crt\"\n");
    const Config crt = loadConfig(path, nullptr);
    CHECK(crt.window.animation.style == AnimationStyle::Crt);
    writeAll(path, "[window]\nanimation = \"spin\"\n");
    std::string err;
    const Config bad = loadConfig(path, &err);
    CHECK(!err.empty());
    CHECK(bad.window.animation.style == AnimationStyle::Auto);
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// The scanner cases Config and ThemeIO used to cover only indirectly.
void testTomlScanner() {
    using namespace pt::toml;

    CHECK(trim("  a b \t") == "a b");
    CHECK(trim("") == "");

    // '#' inside quotes is not a comment; an unquoted one is.
    CHECK(stripComment("a = \"x # y\" # tail") == "a = \"x # y\" ");
    CHECK(stripComment("a = 'x # y'") == "a = 'x # y'");
    CHECK(stripComment("a = \"x\\\"# y\"") == "a = \"x\\\"# y\"");
    CHECK(stripComment("# whole line") == "");
    CHECK(commentIndex("a = \"x # y\"") == std::string::npos);
    CHECK(commentIndex("a = 1 # tail") == 6);

    CHECK(findEquals("a = \"x=y\"") == 2);
    CHECK(findEquals("no equals") == std::string::npos);
    std::string key;
    std::string value;
    CHECK(splitKeyValue("  name = \"nord\"  ", &key, &value));
    CHECK(key == "name");
    CHECK(value == "\"nord\"");

    std::string text;
    CHECK(parseQuoted("\"a\\\"b\\n\\t\\\\c\"", &text) == true);
    CHECK(text == "a\"b\n\t\\c");
    CHECK(parseQuoted("'literal \\n'", &text));
    CHECK(text == "literal \\n");  // single quotes do not process escapes
    CHECK(parseQuoted("\"\\u4e2d\"", &text));
    CHECK(text == "\xE4\xB8\xAD");
    CHECK(!parseQuoted("\"unterminated", &text));
    CHECK(!parseQuoted("\"a\" trailing", &text));

    long long iv = 0;
    CHECK(parseInt("42", &iv) && iv == 42);
    CHECK(!parseInt("42x", &iv));
    CHECK(!parseInt("", &iv));
    float fv = 0.0f;
    CHECK(parseFloat("1.5", &fv) && fv > 1.49f && fv < 1.51f);
    CHECK(!parseFloat("nan", &fv));
    CHECK(!parseFloat("1.5x", &fv));
    bool bv = false;
    CHECK(parseBool("true", &bv) && bv);
    CHECK(parseBool("false", &bv) && !bv);
    CHECK(!parseBool("TRUE", &bv));

    std::vector<std::string> items;
    CHECK(parseStringArray("[\"a\", 'b',]", &items));
    CHECK(items.size() == 2 && items[0] == "a" && items[1] == "b");
    // "[]" has never been accepted by the config loader; keep that behaviour
    // even though a general TOML parser would allow it.
    CHECK(!parseStringArray("[]", &items));
    CHECK(!parseStringArray("[a]", &items));
    CHECK(!parseStringArray("[\"a\"", &items));

    uint32_t rgb = 0;
    CHECK(parseHexColor("#A1b2C3", &rgb) && rgb == 0xA1B2C3u);
    CHECK(parseHexColor("#11223380", &rgb) && rgb == 0x112233u);
    CHECK(!parseHexColor("#12345", &rgb));
    CHECK(!parseHexColor("#gggggg", &rgb));

    CHECK(bracketBalance("a = [\"[x]\", ']']") == 0);
    CHECK(bracketBalance("a = [") == 1);
    CHECK(bracketBalance("a = 1 # [") == 0);

    // Multi-line arrays fold into one logical line; the line number is the
    // first physical line.
    const auto lines = logicalLines(
        "palette = [\n"
        "  \"#000000\",  # black\n"
        "  '#ffffff',\n"
        "]\n"
        "font = 1\n");
    CHECK(lines.size() == 2);
    CHECK(lines[0].number == 1);
    CHECK(contains(lines[0].text, "\"#000000\""));
    CHECK(contains(lines[0].text, "'#ffffff'"));
    CHECK(lines[1].number == 5);
    CHECK(lines[1].text == "font = 1");

    std::string section;
    bool unterminated = false;
    CHECK(parseSectionHeader("[theme]", &section, &unterminated));
    CHECK(section == "theme" && !unterminated);
    CHECK(parseSectionHeader("[colors.normal]", &section, &unterminated));
    CHECK(section == "colors.normal");
    CHECK(!parseSectionHeader("[broken", &section, &unterminated));
    CHECK(unterminated);
    CHECK(!parseSectionHeader("key = 1", &section, &unterminated));
    CHECK(!unterminated);
}

// The shared scanner is also on Config's and ThemeIO's real paths.
void testScannerIntegration() {
    const std::string path = "/tmp/popterm-schema-scanner.toml";
    writeAll(path,
             "[term]\n"
             "shell = \"a#b\" # the '#' in the value is not a comment\n"
             "\n"
             "[theme]\n"
             "palette = [\n"
             "  \"#010101\", # folded line\n"
             "  \"#020202\",\n"
             "]\n");

    std::string err;
    const Config cfg = loadConfig(path, &err);
    CHECK(err.empty());
    CHECK(cfg.shell == "a#b");
    CHECK(cfg.theme.palette[0] == Color::rgb(0x01, 0x01, 0x01));
    CHECK(cfg.theme.palette[1] == Color::rgb(0x02, 0x02, 0x02));
    std::remove(path.c_str());
    std::remove((path + ".bak").c_str());
}

// [ui_font] is an independent section next to the terminal [font] rows:
// empty path falls back to the system UI face and the default body size 17
// preserves the historical 17/14/23/13 point set.
void testUiFontRows() {
    const ConfigKey* path = findConfigKey("ui_font.path");
    const ConfigKey* size = findConfigKey("ui_font.size");
    CHECK(path != nullptr && size != nullptr);
    if (!path || !size) return;
    CHECK(path->kind == ConfigValueKind::String);
    CHECK(path->uiFontStringField == &UiFontSpec::path);
    CHECK(path->defaultValueText() == "\"\"");
    CHECK(path->widget == SettingsWidget::FontPicker);
    CHECK(path->tab == SettingsTab::Appearance);
    CHECK(path->group == SettingsGroup::UiFont);
    CHECK(path->panelOrder == 3);
    CHECK(size->kind == ConfigValueKind::Int);
    CHECK(size->uiFontIntField == &UiFontSpec::px);
    CHECK(size->defaultValueText() == "17");
    CHECK(size->widget == SettingsWidget::SliderInt);
    CHECK(size->tab == SettingsTab::Appearance);
    CHECK(size->group == SettingsGroup::UiFont);
    CHECK(size->panelOrder == 4);

    const std::string file = "/tmp/popterm-schema-ui-font.toml";
    writeAll(file,
             "[font]\nsize = 14\n\n"
             "[ui_font]\npath = \"/tmp/ui.ttf\"\nsize = 20\n");
    const Config cfg = loadConfig(file, nullptr);
    CHECK(cfg.font.px == 14);
    CHECK(cfg.uiFont.px == 20);
    CHECK(cfg.uiFont.path == "/tmp/ui.ttf");
    std::remove(file.c_str());
    std::remove((file + ".bak").c_str());
}

// The settings panel order and ranges were migrated from hand-written rows;
// these checks pin them so a table edit cannot silently move a control.
void testPanelMetadata() {
    auto names = [](SettingsTab tab) {
        std::vector<std::string> out;
        for (const ConfigKey* key : settingsKeys(tab)) {
            out.push_back(configKeyName(*key));
        }
        return out;
    };

    const std::vector<std::string> appearance{
        "font.path",       "font.size",        "font.line_height",
        "ui_font.path",    "ui_font.size",     "theme.name",
        "theme.file",      "misc.padding"};
    CHECK(names(SettingsTab::Appearance) == appearance);

    const std::vector<std::string> window{
        "window.placement",  "window.width",      "window.height",
        "window.animate",    "window.animation",  "window.duration_ms",
        "window.corner_radius", "window.shadow",  "window.always_on_top",
        "window.opacity",    "tabs.show",         "tabs.height"};
    CHECK(names(SettingsTab::Window) == window);

    std::vector<std::string> terminal{
        "term.scrollback_bytes", "term.cursor_style", "term.cursor_blink",
        "term.bell", "rail.show", "term.osc52", "term.copy_on_select",
        "term.notifications"};
#if defined(__APPLE__)
    // The macOS Option switch sits right after the bell row; other hosts
    // drop it and keep the remaining rows in the same order.
    terminal.insert(terminal.begin() + 4, "input.mac_option_as_meta");
#endif
    CHECK(names(SettingsTab::Terminal) == terminal);

    const std::vector<std::string> shortcuts{
        "keys.hotkey",      "keys.settings",  "keys.search",
        "keys.scroll_up",   "keys.scroll_down", "keys.page_up",
        "keys.page_down",   "keys.scroll_top", "keys.scroll_bottom",
        "keys.copy",        "keys.paste",     "keys.new_tab",
        "keys.close_tab",   "keys.next_tab",  "keys.prev_tab",
        "keys.split_vertical", "keys.split_horizontal",
        "keys.focus_pane_left", "keys.focus_pane_right",
        "keys.focus_pane_up", "keys.focus_pane_down",
        "keys.resize_pane_left", "keys.resize_pane_right",
        "keys.resize_pane_up", "keys.resize_pane_down",
        "keys.toggle_pane_zoom",
        "keys.toggle_zoom", "keys.minimize_window", "keys.hide_window",
        "keys.quit_app", "keys.clear_screen", "keys.font_zoom_in",
        "keys.font_zoom_out", "keys.font_zoom_reset"};
    CHECK(names(SettingsTab::Shortcuts) == shortcuts);

    const std::vector<std::string> update{"update.check", "update.url"};
    CHECK(names(SettingsTab::Update) == update);

    struct Range {
        const char* key;
        double uiMin;
        double uiMax;
        double loadMin;
        double loadMax;
    };
    const Range ranges[] = {
        {"font.size", 8, 40, 1, 1024},
        {"ui_font.size", 8, 40, 1, 1024},
        {"font.line_height", 0.8, 2.0, 0.0, 10.0},
        {"misc.padding", 0, 40, 0, 10000},
        {"window.width", 400, 3000, 1, 100000},
        {"window.height", 200, 2000, 1, 100000},
        {"window.duration_ms", 0, 1000, 0, 10000},
        {"window.corner_radius", 0, 32, 0, 64},
        {"window.opacity", 0.30, 1.0, 0.0, 1.0},
        {"tabs.height", 0, 60, 0, 200},
        {"app.hide_delay_ms", 0, 2000, 0, 10000},
        {"term.scrollback_bytes", 0, 64, 0, 0x7FFFFFFF},
    };
    for (const Range& range : ranges) {
        const ConfigKey* key = findConfigKey(range.key);
        CHECK(key != nullptr);
        if (!key) continue;
        CHECK(key->uiMin == range.uiMin);
        CHECK(key->uiMax == range.uiMax);
        CHECK(key->minValue == range.loadMin);
        CHECK(key->maxValue == range.loadMax);
    }
    CHECK(findConfigKey("font.line_height")->minInclusive == false);
}

}  // namespace

int main() {
    testTableShape();
    testRoundTrips();
    testDefaults();
    testInvalidValues();
    testCompleteness();
    testRailShowRow();
    testOsc52Row();
    testCopyOnSelectRow();
    testNotificationsRow();
    testCapabilityRowText();
    testFontZoomRows();
    testUiFontRows();
    testPaneZoomRow();
    testMacOptionAsMetaRow();
    testAnimationRow();
    testPanelMetadata();
    testTomlScanner();
    testScannerIntegration();

    if (gFailures) {
        std::fprintf(stderr, "%d schema test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all schema tests passed\n");
    return EXIT_SUCCESS;
}
