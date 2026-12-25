#include "app/ConfigSchema.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "core/HttpUrl.h"
#include "core/Locale.h"
#include "core/Log.h"
#include "core/Toml.h"

namespace pt {
namespace {

// ---------------------------------------------------------------------------
// Enum hooks. The C++ enums and the config spellings do not share numeric
// values, so each enum key provides a getter/setter plus a spelling table.
// ---------------------------------------------------------------------------

int placementGet(const Config& cfg) {
    return std::to_underlying(cfg.window.placement);
}

void placementSet(Config& cfg, int value) {
    cfg.window.placement = static_cast<PlacementMode>(value);
}

int easeGet(const Config& cfg) {
    return std::to_underlying(cfg.window.animation.ease);
}

void easeSet(Config& cfg, int value) {
    cfg.window.animation.ease = static_cast<Ease>(value);
}

int animationStyleGet(const Config& cfg) {
    return std::to_underlying(cfg.window.animation.style);
}

void animationStyleSet(Config& cfg, int value) {
    cfg.window.animation.style = static_cast<AnimationStyle>(value);
}

int cursorStyleGet(const Config& cfg) { return cfg.cursorShape; }

void cursorStyleSet(Config& cfg, int value) { cfg.cursorShape = value; }

int bellGet(const Config& cfg) { return std::to_underlying(cfg.bell); }

void bellSet(Config& cfg, int value) {
    cfg.bell = static_cast<BellMode>(value);
}

int osc52Get(const Config& cfg) { return std::to_underlying(cfg.osc52); }

void osc52Set(Config& cfg, int value) {
    cfg.osc52 = static_cast<Osc52Mode>(value);
}

int languageGet(const Config& cfg) {
    if (cfg.language == "zh") return 1;
    if (cfg.language == "en") return 2;
    return 0;
}

void languageSet(Config& cfg, int value) {
    static const char* const kValues[] = {"auto", "zh", "en"};
    if (value >= 0 && value < 3) cfg.language = kValues[value];
}

constexpr ConfigEnumValue kPlacementValues[] = {
    {"center", 0, "center", "居中"},
    {"cursor-screen", 1, "cursor-screen", "跟随光标屏幕"},
    {"dropdown-top", 2, "dropdown-top", "顶部下拉"},
    {"bottom", 3, "bottom", "底部"},
    {"left", 4, "left", "左侧"},
    {"right", 5, "right", "右侧"},
};

constexpr ConfigEnumValue kEaseValues[] = {
    {"linear", 0, "linear", "linear"},
    {"outcubic", 1, "outcubic", "outcubic"},
    {"outquint", 2, "outquint", "outquint"},
    {"inoutcubic", 3, "inoutcubic", "inoutcubic"},
    {"outback", 4, "outback", "outback"},
};

constexpr ConfigEnumValue kAnimationValues[] = {
    {"auto", 0, "Auto", "自动"},
    {"fade", 1, "Fade", "淡入淡出"},
    {"scale", 2, "Scale", "缩放"},
    {"slide", 3, "Slide", "滑入"},
    {"wipe", 4, "Wipe", "擦除"},
    {"crt", 5, "CRT", "CRT 开机"},
};

constexpr ConfigEnumValue kCursorValues[] = {
    {"block", 1, "block", "方块"},
    {"underline", 2, "underline", "下划线"},
    {"bar", 3, "bar", "竖线"},
};

constexpr ConfigEnumValue kBellValues[] = {
    {"visual", 0, "visual", "视觉"},
    {"audible", 1, "audible", "声音"},
    {"off", 2, "off", "关闭"},
};

constexpr ConfigEnumValue kOsc52Values[] = {
    {"off", 0, "off", "关闭"},
    {"write", 1, "write", "写入"},
    {"read-write", 2, "read-write", "读写"},
};

constexpr ConfigEnumValue kLanguageValues[] = {
    {"auto", 0, "Auto", "Auto"},
    {"zh", 1, "中文", "中文"},
    {"en", 2, "English", "English"},
};

template <class T, std::size_t N>
constexpr int countOf(const T (&)[N]) {
    return static_cast<int>(N);
}

// ---------------------------------------------------------------------------
// Field access. Nested structs need their own pointer type, so these helpers
// are the single place that knows how a descriptor points into Config.
// ---------------------------------------------------------------------------

int* intTarget(Config& cfg, const ConfigKey& key) {
    if (key.intField) return &(cfg.*(key.intField));
    if (key.windowIntField) return &(cfg.window.*(key.windowIntField));
    if (key.animationIntField) {
        return &(cfg.window.animation.*(key.animationIntField));
    }
    if (key.fontIntField) return &(cfg.font.*(key.fontIntField));
    if (key.uiFontIntField) return &(cfg.uiFont.*(key.uiFontIntField));
    return nullptr;
}

const int* intTarget(const Config& cfg, const ConfigKey& key) {
    if (key.intField) return &(cfg.*(key.intField));
    if (key.windowIntField) return &(cfg.window.*(key.windowIntField));
    if (key.animationIntField) {
        return &(cfg.window.animation.*(key.animationIntField));
    }
    if (key.fontIntField) return &(cfg.font.*(key.fontIntField));
    if (key.uiFontIntField) return &(cfg.uiFont.*(key.uiFontIntField));
    return nullptr;
}

float* floatTarget(Config& cfg, const ConfigKey& key) {
    if (key.floatField) return &(cfg.*(key.floatField));
    if (key.windowFloatField) return &(cfg.window.*(key.windowFloatField));
    if (key.fontFloatField) return &(cfg.font.*(key.fontFloatField));
    return nullptr;
}

const float* floatTarget(const Config& cfg, const ConfigKey& key) {
    if (key.floatField) return &(cfg.*(key.floatField));
    if (key.windowFloatField) return &(cfg.window.*(key.windowFloatField));
    if (key.fontFloatField) return &(cfg.font.*(key.fontFloatField));
    return nullptr;
}

bool* boolTarget(Config& cfg, const ConfigKey& key) {
    if (key.boolField) return &(cfg.*(key.boolField));
    if (key.windowBoolField) return &(cfg.window.*(key.windowBoolField));
    if (key.animationBoolField) {
        return &(cfg.window.animation.*(key.animationBoolField));
    }
    return nullptr;
}

const bool* boolTarget(const Config& cfg, const ConfigKey& key) {
    if (key.boolField) return &(cfg.*(key.boolField));
    if (key.windowBoolField) return &(cfg.window.*(key.windowBoolField));
    if (key.animationBoolField) {
        return &(cfg.window.animation.*(key.animationBoolField));
    }
    return nullptr;
}

std::string* stringTarget(Config& cfg, const ConfigKey& key) {
    if (key.stringField) return &(cfg.*(key.stringField));
    if (key.fontStringField) return &(cfg.font.*(key.fontStringField));
    if (key.uiFontStringField) {
        return &(cfg.uiFont.*(key.uiFontStringField));
    }
    return nullptr;
}

const std::string* stringTarget(const Config& cfg, const ConfigKey& key) {
    if (key.stringField) return &(cfg.*(key.stringField));
    if (key.fontStringField) return &(cfg.font.*(key.fontStringField));
    if (key.uiFontStringField) {
        return &(cfg.uiFont.*(key.uiFontStringField));
    }
    return nullptr;
}

Color* colorTarget(Config& cfg, const ConfigKey& key) {
    if (key.colorField) return &(cfg.theme.*(key.colorField));
    if (key.paletteIndex >= 0) return &cfg.theme.palette[key.paletteIndex];
    return nullptr;
}

const Color* colorTarget(const Config& cfg, const ConfigKey& key) {
    if (key.colorField) return &(cfg.theme.*(key.colorField));
    if (key.paletteIndex >= 0) return &cfg.theme.palette[key.paletteIndex];
    return nullptr;
}

// ---------------------------------------------------------------------------
// Rendering (same output format as the old hand-written diff).
// ---------------------------------------------------------------------------

std::string quoteStr(const std::string& s) {
    std::string out = "\"";
    for (const unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    char escape[8];
                    std::snprintf(escape, sizeof(escape), "\\u%04X",
                                  static_cast<unsigned>(c));
                    out += escape;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
    return out;
}

std::string colorStr(const Color& color, const Theme& theme) {
    const uint32_t rgb = theme.resolve(color, 0);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "\"#%02x%02x%02x\"",
                  static_cast<unsigned>((rgb >> 16) & 0xFFu),
                  static_cast<unsigned>((rgb >> 8) & 0xFFu),
                  static_cast<unsigned>(rgb & 0xFFu));
    return buf;
}

std::string paletteStr(const Theme& theme) {
    std::string out = "[";
    for (int i = 0; i < kThemePaletteSize; ++i) {
        if (i != 0) out += ", ";
        out += colorStr(theme.palette[i], theme);
    }
    out += "]";
    return out;
}

const ConfigEnumValue* enumEntry(const ConfigKey& key, int value) {
    if (!key.enumValues) return nullptr;
    for (int i = 0; i < key.enumCount; ++i) {
        if (key.enumValues[i].value == value) return &key.enumValues[i];
    }
    return key.enumCount > 0 ? &key.enumValues[0] : nullptr;
}

// ---------------------------------------------------------------------------
// Error text.
// ---------------------------------------------------------------------------

std::string formatError(const ConfigKey&, const char* pattern,
                        const std::string& name) {
    if (!pattern) return {};
    std::string out = pattern;
    constexpr std::string_view kPlaceholder = "{name}";
    std::size_t pos = 0;
    while ((pos = out.find(kPlaceholder, pos)) != std::string::npos) {
        out.replace(pos, kPlaceholder.size(), name);
        pos += name.size();
    }
    return out;
}

bool inRange(const ConfigKey& key, double value) {
    const bool aboveMin =
        key.minInclusive ? value >= key.minValue : value > key.minValue;
    return aboveMin && value <= key.maxValue;
}

// ---------------------------------------------------------------------------
// Special loaders: the two theme selectors and the language spelling list.
// Keeping them out of the generic switch is what lets theme.file stay
// "pre-scan only" and theme.name keep its warn-instead-of-fail behaviour.
// ---------------------------------------------------------------------------

bool applyThemeName(Config& cfg, const ConfigKey& key, const std::string& name,
                    const std::string& raw, bool themeFromFile,
                    std::string* error) {
    std::string value;
    if (!toml::parseQuoted(raw, &value)) {
        *error = formatError(key, "expected a quoted string for {name}", name);
        return false;
    }
    if (value.empty()) {
        if (!themeFromFile) cfg.themeName.clear();
        return true;
    }
    const int index = findThemePreset(value);
    if (index >= 0) {
        // Aliases and display names resolve to the preset index, so the
        // stored name is always the canonical slug: a later diff rewrites an
        // old spelling. Config::load warns about deprecated aliases.
        if (!themeFromFile) cfg.themeName = themePresetSlug(index);
        return true;
    }
    // A typo must not discard the whole file; the base theme applied by the
    // pre-scan (or the default) stays and no unknown slug is stored.
    logWarn("config: unknown theme '{}'{}", value.c_str(),
            themeFromFile ? " (ignored; theme.file is active)"
                          : "; keeping the current theme");
    return true;
}

bool applyLanguage(Config& cfg, const ConfigKey& key, const std::string& name,
                   const std::string& raw, std::string* error) {
    std::string value;
    if (!toml::parseQuoted(raw, &value)) {
        *error = formatError(key, "expected a quoted string for {name}", name);
        return false;
    }
    // Accept the same spellings as Locale::resolveUiLanguage and store the
    // canonical "auto"/"zh"/"en" value.
    const std::string canonical = canonicalUiLanguageSetting(value);
    if (canonical.empty()) {
        *error = formatError(
            key,
            "expected auto|zh|en (or a Chinese/English locale name) for {name}",
            name);
        return false;
    }
    cfg.language = canonical;
    return true;
}

bool applyColorArray(Config& cfg, const ConfigKey& key,
                     const std::string& name, const std::string& raw,
                     std::string* error) {
    std::vector<std::string> items;
    if (!toml::parseStringArray(raw, &items)) {
        *error = formatError(key, key.valueError, name);
        return false;
    }
    // The saved/edited palette is the 16 ANSI colours by design. Extra entries
    // are ignored with a warning instead of being stored in slots the diff,
    // preset selection and save path never read back.
    const std::size_t count =
        std::min<std::size_t>(items.size(), kThemePaletteSize);
    if (items.size() > static_cast<std::size_t>(kThemePaletteSize)) {
        logWarn("config: theme.palette has {} entries; using the first {}",
                items.size(), kThemePaletteSize);
    }

    // Parse everything before committing so a bad entry does not leave the
    // first half of the palette applied.
    Color parsed[kThemePaletteSize];
    for (std::size_t i = 0; i < count; ++i) {
        uint32_t rgb = 0;
        if (!toml::parseHexColor(items[i], &rgb)) {
            *error = "invalid colour in " + name + " at index " +
                     std::to_string(i);
            return false;
        }
        parsed[i] = Color::rgb(static_cast<uint8_t>((rgb >> 16) & 0xFFu),
                               static_cast<uint8_t>((rgb >> 8) & 0xFFu),
                               static_cast<uint8_t>(rgb & 0xFFu));
    }
    for (std::size_t i = 0; i < count; ++i) cfg.theme.palette[i] = parsed[i];
    return true;
}

// ---------------------------------------------------------------------------
// The table
// ---------------------------------------------------------------------------
// Rows are in diff() emission order so patch output keeps the historical key
// order. Panel order is a separate field because the settings tabs group
// related rows differently (e.g. tab-bar controls sit in the Window tab).
// uiStep documents the widget granularity; ImGui sliders have no step.

constexpr ConfigKey kConfigKeys[] = {
    // ----- [app] -----------------------------------------------------------
    // Schema version of the file. Loaded before anything else is migrated;
    // after a successful load-time migration Config::load patches the new
    // value back into the file (comments/unknown keys preserved), so the next
    // launch does not migrate again. A malformed value warns and is treated as
    // current. Hidden from the panel.
    {.section = "app",
     .key = "config_version",
     .kind = ConfigValueKind::Int,
     .intField = &Config::configVersion,
     .minValue = 0,
     .maxValue = 0x7FFFFFFF,
     .valueError = "expected a non-negative integer for {name}"},
    {.section = "app",
     .key = "prewarm",
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::prewarm,
     .valueError = "expected true/false for {name}"},
    {.section = "app",
     .key = "language",
     .kind = ConfigValueKind::String,
     .special = ConfigSpecial::Language,
     .stringField = &Config::language,
     .enumGet = languageGet,
     .enumSet = languageSet,
     .enumValues = kLanguageValues,
     .enumCount = countOf(kLanguageValues),
     .valueError =
         "expected auto|zh|en (or a Chinese/English locale name) for {name}",
     .tab = SettingsTab::Behavior,
     .group = SettingsGroup::General,
     .panelOrder = 0,
     .widget = SettingsWidget::Combo,
     .labelEn = "Language",
     .labelZh = "语言"},
    {.section = "app",
     .key = "hide_on_focus_loss",
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::hideOnFocusLoss,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Behavior,
     .group = SettingsGroup::General,
     .panelOrder = 1,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Hide on focus loss",
     .labelZh = "失焦时隐藏"},
    {.section = "app",
     .key = "hide_delay_ms",
     .kind = ConfigValueKind::Int,
     .intField = &Config::hideDelayMs,
     .minValue = 0,
     .maxValue = 10000,
     .valueError = "expected 0..10000 for {name}",
     .tab = SettingsTab::Behavior,
     .group = SettingsGroup::General,
     .panelOrder = 2,
     .widget = SettingsWidget::SliderInt,
     .labelEn = "Hide delay (ms)",
     .labelZh = "隐藏延迟（毫秒）",
     .uiMin = 0,
     .uiMax = 2000},
    {.section = "app",
     .key = "quit_on_shell_exit",
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::quitOnShellExit,
     .valueError = "expected true/false for {name}"},

    // ----- [window] --------------------------------------------------------
    {.section = "window",
     .key = "placement",
     .id = ConfigKeyId::WindowPlacement,
     .kind = ConfigValueKind::Enum,
     .enumGet = placementGet,
     .enumSet = placementSet,
     .enumValues = kPlacementValues,
     .enumCount = countOf(kPlacementValues),
     .valueError =
         "invalid {name} (center|cursor-screen|dropdown-top|bottom|left|right)",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Placement,
     .panelOrder = 0,
     .widget = SettingsWidget::Combo,
     .labelEn = "Placement",
     .labelZh = "弹出位置",
     .tooltipEn = "Where the popup rests; auto animation also follows it.",
     .tooltipZh = "弹窗的停靠位置；auto 动画也会跟随它。"},
    {.section = "window",
     .key = "width",
     .kind = ConfigValueKind::Int,
     .windowIntField = &WindowSpec::widthPx,
     .minValue = 1,
     .maxValue = 100000,
     .valueError = "expected a positive integer for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Placement,
     .panelOrder = 1,
     .widget = SettingsWidget::SliderInt,
     .labelEn = "Width (next launch)",
     .labelZh = "宽度（下次启动生效）",
     .tooltipEn = "Applied when the popup window is created at process "
                  "startup. Resize the window by its edges for a change that "
                  "takes effect now; editing this value does not resize the "
                  "current window.",
     .tooltipZh = "仅在下次启动创建弹窗时生效；拖动窗口边缘可立即缩放当前窗口，"
                  "这里修改的值不会立刻改变当前窗口大小。",
     .uiMin = 400,
     .uiMax = 3000},
    {.section = "window",
     .key = "height",
     .kind = ConfigValueKind::Int,
     .windowIntField = &WindowSpec::heightPx,
     .minValue = 1,
     .maxValue = 100000,
     .valueError = "expected a positive integer for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Placement,
     .panelOrder = 2,
     .widget = SettingsWidget::SliderInt,
     .labelEn = "Height (next launch)",
     .labelZh = "高度（下次启动生效）",
     .tooltipEn = "Applied when the popup window is created at process "
                  "startup. Resize the window by its edges for a change that "
                  "takes effect now; editing this value does not resize the "
                  "current window.",
     .tooltipZh = "仅在下次启动创建弹窗时生效；拖动窗口边缘可立即缩放当前窗口，"
                  "这里修改的值不会立刻改变当前窗口大小。",
     .uiMin = 200,
     .uiMax = 2000},
    {.section = "window",
     .key = "margin",
     .kind = ConfigValueKind::Int,
     .windowIntField = &WindowSpec::marginPx,
     .minValue = 0,
     .maxValue = 10000,
     .valueError = "expected a non-negative integer for {name}"},
    {.section = "window",
     .key = "screen_padding",
     .kind = ConfigValueKind::Int,
     .windowIntField = &WindowSpec::screenPaddingPx,
     .minValue = 0,
     .maxValue = 10000,
     .valueError = "expected a non-negative integer for {name}"},
    {.section = "window",
     .key = "opacity",
     .id = ConfigKeyId::WindowOpacity,
     .kind = ConfigValueKind::Float,
     .windowFloatField = &WindowSpec::opacity,
     .minValue = 0,
     .maxValue = 1,
     .valueError = "expected a number in [0, 1] for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Appearance,
     .panelOrder = 9,
     .widget = SettingsWidget::SliderFloat,
     .labelEn = "Opacity",
     .labelZh = "透明度",
     .tooltipEn = "Whole-window transparency; text fades with it. Needs "
                  "compositor per-window alpha or in-app renderer blending; "
                  "the panel disables it when neither is available.",
     .tooltipZh = "整窗半透明，文字也会一起变淡；需要合成器逐窗口 alpha 或渲染器"
                  "应用内混合，两者都没有时面板会禁用此项。",
     .uiMin = 0.30,
     .uiMax = 1.0,
     .uiStep = 0.01},
    {.section = "window",
     .key = "always_on_top",
     .id = ConfigKeyId::WindowAlwaysOnTop,
     .kind = ConfigValueKind::Bool,
     .windowBoolField = &WindowSpec::alwaysOnTop,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Appearance,
     .panelOrder = 8,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Always on top",
     .labelZh = "置顶",
     .tooltipEn = "Keep the popup above other applications; it still comes "
                  "to the front when summoned.",
     .tooltipZh = "让弹窗压在其他应用上面；被唤出时仍会到前台。"},
    {.section = "window",
     .key = "animate",
     .kind = ConfigValueKind::Bool,
     .animationBoolField = &AnimationSpec::enabled,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Animation,
     .panelOrder = 3,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Animate",
     .labelZh = "动画"},
    {.section = "window",
     .key = "animation",
     .kind = ConfigValueKind::Enum,
     .enumGet = animationStyleGet,
     .enumSet = animationStyleSet,
     .enumValues = kAnimationValues,
     .enumCount = countOf(kAnimationValues),
     .valueError = "invalid {name} (auto|fade|scale|slide|wipe|crt)",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Animation,
     .panelOrder = 4,
     .widget = SettingsWidget::Combo,
     .labelEn = "Animation",
     .labelZh = "动画风格",
     .tooltipEn = "How the popup appears; auto follows the placement.",
     .tooltipZh = "弹出动作；auto 跟随弹出位置。"},
    {.section = "window",
     .key = "duration_ms",
     .kind = ConfigValueKind::Int,
     .animationIntField = &AnimationSpec::durationMs,
     .minValue = 0,
     .maxValue = 10000,
     .valueError = "expected a non-negative integer for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Animation,
     .panelOrder = 5,
     .widget = SettingsWidget::SliderInt,
     .labelEn = "Duration (ms)",
     .labelZh = "时长（毫秒）",
     .uiMin = 0,
     .uiMax = 1000},
    {.section = "window",
     .key = "ease",
     .kind = ConfigValueKind::Enum,
     .enumGet = easeGet,
     .enumSet = easeSet,
     .enumValues = kEaseValues,
     .enumCount = countOf(kEaseValues),
     .valueError =
         "invalid {name} (linear|outcubic|outquint|inoutcubic|outback)"},
    {.section = "window",
     .key = "corner_radius",
     .id = ConfigKeyId::WindowCornerRadius,
     .kind = ConfigValueKind::Int,
     .windowIntField = &WindowSpec::cornerRadiusPx,
     .minValue = 0,
     .maxValue = 64,
     .valueError = "expected 0..64 for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Appearance,
     .panelOrder = 6,
     .widget = SettingsWidget::SliderInt,
     .labelEn = "Corner radius",
     .labelZh = "圆角半径",
     .tooltipEn = "Rounded window corners; needs a compositing transparent "
                  "window. macOS clips the native window layer, Linux masks "
                  "the corners in the renderer; the panel disables it when "
                  "the current renderer cannot blend the mask.",
     .tooltipZh = "窗口圆角，需要能合成透明窗口；macOS 由原生窗口层裁剪，Linux 由"
                  "渲染器遮罩四角，当前渲染器无法合成遮罩时面板会禁用此项。",
     .uiMin = 0,
     .uiMax = 32},
    {.section = "window",
     .key = "shadow",
     .id = ConfigKeyId::WindowShadow,
     .kind = ConfigValueKind::Bool,
     .windowBoolField = &WindowSpec::shadow,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::Appearance,
     .panelOrder = 7,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Shadow",
     .labelZh = "阴影",
     .tooltipEn = "Native window shadow (macOS only). Linux lets the "
                  "compositor decide the shadow, so the panel disables this "
                  "row there.",
     .tooltipZh = "窗口投影（仅 macOS）；Linux 由合成器决定阴影，面板在 Linux "
                  "上会禁用此项。"},

    // ----- [font] ----------------------------------------------------------
    {.section = "font",
     .key = "path",
     .kind = ConfigValueKind::String,
     .fontStringField = &FontSpec::path,
     .tab = SettingsTab::Appearance,
     .group = SettingsGroup::Font,
     .panelOrder = 0,
     .widget = SettingsWidget::FontPicker,
     .labelEn = "Font file",
     .labelZh = "字体文件",
     .tooltipEn = "Empty = system monospace. The list holds font files found "
                  "in the system and user font folders; a Nerd Font Mono file "
                  "shows icons.",
     .tooltipZh = "留空使用系统等宽字体；列表来自系统与用户字体目录，"
                  "Nerd Font Mono 文件可显示图标。"},
    {.section = "font",
     .key = "size",
     .kind = ConfigValueKind::Int,
     .fontIntField = &FontSpec::px,
     .minValue = 1,
     .maxValue = 1024,
     .valueError = "expected a positive integer for {name}",
     .tab = SettingsTab::Appearance,
     .group = SettingsGroup::Font,
     .panelOrder = 1,
     .widget = SettingsWidget::SliderInt,
     .labelEn = "Font size",
     .labelZh = "字号",
     .uiMin = 8,
     .uiMax = 40},
    {.section = "font",
     .key = "line_height",
     .kind = ConfigValueKind::Float,
     .fontFloatField = &FontSpec::lineHeight,
     .minValue = 0.0,
     .maxValue = 10.0,
     .minInclusive = false,
     .valueError = "expected a positive number for {name}",
     .tab = SettingsTab::Appearance,
     .group = SettingsGroup::Font,
     .panelOrder = 2,
     .widget = SettingsWidget::SliderFloat,
     .labelEn = "Line height",
     .labelZh = "行高",
     .uiMin = 0.8,
     .uiMax = 2.0,
     .uiStep = 0.01},

    // ----- [ui_font] -------------------------------------------------------
    {.section = "ui_font",
     .key = "path",
     .kind = ConfigValueKind::String,
     .uiFontStringField = &UiFontSpec::path,
     .tab = SettingsTab::Appearance,
     .group = SettingsGroup::UiFont,
     .panelOrder = 3,
     .widget = SettingsWidget::FontPicker,
     .labelEn = "UI font file",
     .labelZh = "界面字体文件",
     .tooltipEn = "Font for the settings panel only; empty = platform UI "
                  "sans. Independent of the terminal font.",
     .tooltipZh = "只用于设置面板；留空使用系统界面字体，"
                  "与终端字体互不影响。"},
    {.section = "ui_font",
     .key = "size",
     .kind = ConfigValueKind::Int,
     .uiFontIntField = &UiFontSpec::px,
     .minValue = 1,
     .maxValue = 1024,
     .valueError = "expected a positive integer for {name}",
     .tab = SettingsTab::Appearance,
     .group = SettingsGroup::UiFont,
     .panelOrder = 4,
     .widget = SettingsWidget::SliderInt,
     .labelEn = "UI font size",
     .labelZh = "界面字号",
     .tooltipEn = "Base size for panel text; small labels and the title "
                  "scale with it.",
     .tooltipZh = "设置面板正文的字号，小字和标题按比例缩放。",
     .uiMin = 8,
     .uiMax = 40},

    // ----- [term] ----------------------------------------------------------
    {.section = "term",
     .key = "shell",
     .kind = ConfigValueKind::String,
     .stringField = &Config::shell},
    {.section = "term",
     .key = "scrollback_bytes",
     .kind = ConfigValueKind::Int,
     .intField = &Config::scrollbackBytes,
     .minValue = 0,
     .maxValue = 0x7FFFFFFF,
     .valueError = "expected a non-negative integer for {name}",
     .tab = SettingsTab::Terminal,
     .group = SettingsGroup::Display,
     .panelOrder = 0,
     .widget = SettingsWidget::ScrollbackMb,
     .labelEn = "Scrollback (MB)",
     .labelZh = "回滚缓冲（MB）",
     .uiMin = 0,
     .uiMax = 64},
    {.section = "term",
     .key = "cursor_style",
     .kind = ConfigValueKind::Enum,
     .enumGet = cursorStyleGet,
     .enumSet = cursorStyleSet,
     .enumValues = kCursorValues,
     .enumCount = countOf(kCursorValues),
     .valueError = "expected block|underline|bar for {name}",
     .tab = SettingsTab::Terminal,
     .group = SettingsGroup::Display,
     .panelOrder = 1,
     .widget = SettingsWidget::Combo,
     .labelEn = "Cursor",
     .labelZh = "光标"},
    {.section = "term",
     .key = "cursor_blink",
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::cursorBlink,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Terminal,
     .group = SettingsGroup::Display,
     .panelOrder = 2,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Cursor blink",
     .labelZh = "光标闪烁"},
    {.section = "term",
     .key = "bell",
     .id = ConfigKeyId::TermBell,
     .kind = ConfigValueKind::Enum,
     .enumGet = bellGet,
     .enumSet = bellSet,
     .enumValues = kBellValues,
     .enumCount = countOf(kBellValues),
     .valueError = "expected visual|audible|off for {name}",
     .tab = SettingsTab::Terminal,
     .group = SettingsGroup::Display,
     .panelOrder = 3,
     .widget = SettingsWidget::Combo,
     .labelEn = "Bell",
     .labelZh = "响铃",
     .tooltipEn = "How BEL is handled: visual shows an in-app attention border "
                  "while the popup is unfocused; audible uses the system beep "
                  "(macOS, X11/XWayland) and falls back to the border with a "
                  "one-time log warning when no audible path exists; off is "
                  "silent.",
     .tooltipZh = "BEL 的处理方式：visual 在弹窗未聚焦时显示应用内提醒边框；"
                  "audible 使用系统提示音（macOS、X11/XWayland），没有可用声音路径时"
                  "退回提醒边框并记一次警告；off 静默。"},
    {.section = "term",
     .key = "osc52",
     .kind = ConfigValueKind::Enum,
     .enumGet = osc52Get,
     .enumSet = osc52Set,
     .enumValues = kOsc52Values,
     .enumCount = countOf(kOsc52Values),
     .valueError = "expected off|write|read-write for {name}",
     .tab = SettingsTab::Terminal,
     .group = SettingsGroup::Clipboard,
     .panelOrder = 6,
     .widget = SettingsWidget::Combo,
     .labelEn = "OSC 52 clipboard",
     .labelZh = "OSC 52 剪贴板",
     .tooltipEn = "Let programs write the clipboard; read-write also lets "
                  "them read it.",
     .tooltipZh = "允许程序写入剪贴板；read-write 还允许读取。"},
    {.section = "term",
     .key = "copy_on_select",
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::copyOnSelect,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Terminal,
     .group = SettingsGroup::Clipboard,
     .panelOrder = 7,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Copy on select",
     .labelZh = "选中即复制",
     .tooltipEn = "Write a mouse selection to the clipboard as soon as the "
                  "button is released. Keyboard copy is unchanged.",
     .tooltipZh = "鼠标松开后立即把选区写入剪贴板；键盘复制行为不变。"},
    {.section = "term",
     .key = "notifications",
     .id = ConfigKeyId::TermNotifications,
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::notifications,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Terminal,
     .group = SettingsGroup::Notifications,
     .panelOrder = 8,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Desktop notifications",
     .labelZh = "桌面通知",
     .tooltipEn = "Show a system notification for OSC 9 / OSC 777 while the "
                  "app is unfocused. If permission is missing, the daemon is "
                  "unreachable or sending fails, the popup shows the in-app "
                  "attention border and attempts a platform flash. Off "
                  "silences all alerts.",
     .tooltipZh = "应用未聚焦时用系统通知显示 OSC 9 / OSC 777。没有权限、"
                  "通知守护进程不可达或发送失败时，弹窗显示应用内提醒边框并尝试"
                  "平台闪窗。关闭后完全静默。"},

    // ----- [input] ---------------------------------------------------------
    // Keyboard input semantics. The row is macOS-only in the panel, but the
    // key parses, validates and diffs on every platform so one config file
    // can be shared between machines.
    {.section = "input",
     .key = "mac_option_as_meta",
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::macOptionAsMeta,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Terminal,
     .group = SettingsGroup::Input,
     .panelOrder = 4,
     .macOnly = true,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Option as Meta key",
     .labelZh = "Option 作为 Meta 键",
     .tooltipEn = "macOS only: hold Option for ESC-prefixed word editing "
                  "instead of composing characters.",
     .tooltipZh = "仅 macOS：按住 Option 发送 ESC 前缀，用于按词编辑，"
                  "不再合成字符。"},

    // ----- [misc] ----------------------------------------------------------
    {.section = "misc",
     .key = "padding",
     .kind = ConfigValueKind::Int,
     .intField = &Config::paddingPx,
     .minValue = 0,
     .maxValue = 10000,
     .valueError = "expected a non-negative integer for {name}",
     .tab = SettingsTab::Appearance,
     .group = SettingsGroup::Layout,
     .panelOrder = 7,
     .widget = SettingsWidget::SliderInt,
     .labelEn = "Padding",
     .labelZh = "内边距",
     .uiMin = 0,
     .uiMax = 40},

    // ----- [tabs] ----------------------------------------------------------
    {.section = "tabs",
     .key = "show",
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::showTabBar,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::TabBar,
     .panelOrder = 9,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Show tab bar",
     .labelZh = "显示标签栏",
     .tooltipEn = "Thin strip above the grid with one tab per shell; its "
                  "right end carries the settings gear and the strip is the "
                  "in-app drag handle. Turning it off removes both. Settings "
                  "stays reachable with Ctrl/Cmd+, the context menu, "
                  "`popterm --settings`, or the tray menu when available.",
     .tooltipZh = "终端上方的标签条，右端带设置齿轮，整条也是应用内拖动手柄；关闭"
                  "后拖动手柄和设置齿轮都会消失。设置仍可用 Ctrl/Cmd+,、右键菜单、"
                  "`popterm --settings` 或托盘菜单（有托盘时）打开。"},
    {.section = "tabs",
     .key = "height",
     .kind = ConfigValueKind::Int,
     .intField = &Config::tabBarHeightPx,
     .minValue = 0,
     .maxValue = 200,
     .valueError = "expected 0..200 for {name}",
     .tab = SettingsTab::Window,
     .group = SettingsGroup::TabBar,
     .panelOrder = 10,
     .widget = SettingsWidget::SliderInt,
     .labelEn = "Tab bar height",
     .labelZh = "标签栏高度",
     .tooltipEn = "0 = fit the font's line height",
     .tooltipZh = "0 = 按字体行高自动",
     .uiMin = 0,
     .uiMax = 60},

    // ----- [rail] ----------------------------------------------------------
    {.section = "rail",
     .key = "show",
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::railShow,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Terminal,
     .group = SettingsGroup::CommandMarks,
     .panelOrder = 5,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Show command marks",
     .labelZh = "显示命令标记",
     .tooltipEn = "Command marks for shell integration (OSC 133) in the "
                  "right-edge rail; failed commands are red.",
     .tooltipZh = "在右缘标记条显示 shell integration 的命令边界（OSC 133）；失败的命令标红。"},

    // ----- [keys] ----------------------------------------------------------
    {.section = "keys",
     .key = "hotkey",
     .kind = ConfigValueKind::String,
     .stringField = &Config::hotkey,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::General,
     .panelOrder = 0,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Show / hide",
     .labelZh = "显示 / 隐藏"},
    {.section = "keys",
     .key = "scroll_up",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyScrollUp,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Scrolling,
     .panelOrder = 3,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Scroll up",
     .labelZh = "向上滚动"},
    {.section = "keys",
     .key = "scroll_down",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyScrollDown,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Scrolling,
     .panelOrder = 4,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Scroll down",
     .labelZh = "向下滚动"},
    {.section = "keys",
     .key = "page_up",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyPageUp,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Scrolling,
     .panelOrder = 5,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Page up",
     .labelZh = "向上翻页"},
    {.section = "keys",
     .key = "page_down",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyPageDown,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Scrolling,
     .panelOrder = 6,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Page down",
     .labelZh = "向下翻页"},
    {.section = "keys",
     .key = "scroll_top",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyScrollTop,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Scrolling,
     .panelOrder = 7,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "History top",
     .labelZh = "历史顶部"},
    {.section = "keys",
     .key = "scroll_bottom",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyScrollBottom,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Scrolling,
     .panelOrder = 8,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Live bottom",
     .labelZh = "实时底部"},
    {.section = "keys",
     .key = "copy",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyCopy,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Clipboard,
     .panelOrder = 9,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Copy",
     .labelZh = "复制"},
    {.section = "keys",
     .key = "paste",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyPaste,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Clipboard,
     .panelOrder = 10,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Paste",
     .labelZh = "粘贴"},
    {.section = "keys",
     .key = "settings",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keySettings,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::General,
     .panelOrder = 1,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Open settings",
     .labelZh = "打开设置"},
    {.section = "keys",
     .key = "search",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keySearch,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::General,
     .panelOrder = 2,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Search",
     .labelZh = "搜索"},
    {.section = "keys",
     .key = "new_tab",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyNewTab,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Tabs,
     .panelOrder = 11,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "New tab",
     .labelZh = "新建标签页"},
    {.section = "keys",
     .key = "close_tab",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyCloseTab,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Tabs,
     .panelOrder = 12,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Close pane / tab",
     .labelZh = "关闭窗格 / 标签页",
     .tooltipEn = "Closes the focused pane; the last pane closes the tab.",
     .tooltipZh = "关闭聚焦窗格；最后一个窗格关闭整个标签页。"},
    {.section = "keys",
     .key = "next_tab",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyNextTab,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Tabs,
     .panelOrder = 13,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Next tab",
     .labelZh = "下一个标签页"},
    {.section = "keys",
     .key = "prev_tab",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyPrevTab,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Tabs,
     .panelOrder = 14,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Previous tab",
     .labelZh = "上一个标签页"},

    // ----- [keys] panes ----------------------------------------------------
    {.section = "keys",
     .key = "split_vertical",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keySplitVertical,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 15,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Split vertically (right)",
     .labelZh = "垂直分屏（右）",
     .tooltipEn = "Split the focused pane; the new shell opens on the right.",
     .tooltipZh = "拆分聚焦窗格，新 shell 出现在右侧。"},
    {.section = "keys",
     .key = "split_horizontal",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keySplitHorizontal,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 16,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Split horizontally (down)",
     .labelZh = "水平分屏（下）",
     .tooltipEn = "Split the focused pane; the new shell opens below.",
     .tooltipZh = "拆分聚焦窗格，新 shell 出现在下方。"},
    {.section = "keys",
     .key = "focus_pane_left",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyFocusPaneLeft,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 17,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Focus left pane",
     .labelZh = "聚焦左侧窗格"},
    {.section = "keys",
     .key = "focus_pane_right",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyFocusPaneRight,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 18,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Focus right pane",
     .labelZh = "聚焦右侧窗格"},
    {.section = "keys",
     .key = "focus_pane_up",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyFocusPaneUp,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 19,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Focus upper pane",
     .labelZh = "聚焦上方窗格"},
    {.section = "keys",
     .key = "focus_pane_down",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyFocusPaneDown,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 20,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Focus lower pane",
     .labelZh = "聚焦下方窗格"},
    {.section = "keys",
     .key = "resize_pane_left",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyResizePaneLeft,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 21,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Resize pane left",
     .labelZh = "向左调整窗格"},
    {.section = "keys",
     .key = "resize_pane_right",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyResizePaneRight,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 22,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Resize pane right",
     .labelZh = "向右调整窗格"},
    {.section = "keys",
     .key = "resize_pane_up",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyResizePaneUp,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 23,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Resize pane up",
     .labelZh = "向上调整窗格"},
    {.section = "keys",
     .key = "resize_pane_down",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyResizePaneDown,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 24,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Resize pane down",
     .labelZh = "向下调整窗格"},
    {.section = "keys",
     .key = "toggle_pane_zoom",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyTogglePaneZoom,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Panes,
     .panelOrder = 25,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Zoom pane / restore",
     .labelZh = "放大窗格 / 恢复",
     .tooltipEn = "Fills the tab with the focused pane; press again to restore "
                  "the split layout. Per tab and not saved.",
     .tooltipZh = "让聚焦窗格占满标签页，再按一次恢复分屏；按标签页记忆，不保存。"},

    // ----- [keys] window ---------------------------------------------------
    {.section = "keys",
     .key = "toggle_zoom",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyToggleZoom,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Window,
     .panelOrder = 26,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Zoom (maximize / restore)",
     .labelZh = "最大化 / 还原窗口",
     .tooltipEn = "Fill the display's usable area; press again to restore. "
                  "Same as double-clicking the tab bar.",
     .tooltipZh = "铺满当前显示器的可用区域，再按一次恢复；等同双击 tab 栏。"},
    {.section = "keys",
     .key = "minimize_window",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyMinimizeWindow,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Window,
     .panelOrder = 27,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Minimize window",
     .labelZh = "最小化窗口",
     .tooltipEn = "Hides the popup (it has no Dock icon); the global hotkey "
                  "brings it back.",
     .tooltipZh = "隐藏弹窗（没有 Dock 图标）；全局热键再次召出。"},
    {.section = "keys",
     .key = "hide_window",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyHideWindow,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Window,
     .panelOrder = 28,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Hide window",
     .labelZh = "隐藏窗口",
     .tooltipEn = "Hides the popup like the macOS hide command; the global "
                  "hotkey brings it back.",
     .tooltipZh = "像 macOS 的隐藏命令一样收起弹窗；全局热键再次召出。"},
    {.section = "keys",
     .key = "quit_app",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyQuitApp,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::Window,
     .panelOrder = 29,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Quit popterm",
     .labelZh = "退出 popterm",
     .tooltipEn = "Stops the resident process and closes every shell.",
     .tooltipZh = "退出常驻进程，关闭所有 shell。"},
    {.section = "keys",
     .key = "clear_screen",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyClearScreen,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::General,
     .panelOrder = 30,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Clear screen",
     .labelZh = "清屏",
     .tooltipEn = "Clears the scrollback and sends Ctrl+L so the shell "
                  "redraws the screen.",
     .tooltipZh = "清空回滚历史，并向 shell 发送 Ctrl+L 重画屏幕。"},

    // ----- [keys] font zoom ------------------------------------------------
    {.section = "keys",
     .key = "font_zoom_in",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyFontZoomIn,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::General,
     .panelOrder = 31,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Increase font size",
     .labelZh = "放大字号",
     .tooltipEn = "One pixel larger for this session only, between 6 and 72 "
                  "px.",
     .tooltipZh = "本次运行内放大 1 像素，范围 6 到 72 像素。"},
    {.section = "keys",
     .key = "font_zoom_out",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyFontZoomOut,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::General,
     .panelOrder = 32,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Decrease font size",
     .labelZh = "缩小字号",
     .tooltipEn = "One pixel smaller for this session only, between 6 and 72 "
                  "px.",
     .tooltipZh = "本次运行内缩小 1 像素，范围 6 到 72 像素。"},
    {.section = "keys",
     .key = "font_zoom_reset",
     .kind = ConfigValueKind::String,
     .stringField = &Config::keyFontZoomReset,
     .tab = SettingsTab::Shortcuts,
     .group = SettingsGroup::General,
     .panelOrder = 33,
     .widget = SettingsWidget::Hotkey,
     .labelEn = "Reset font size",
     .labelZh = "重置字号",
     .tooltipEn = "Back to the configured [font] size; nothing is written to "
                  "the config.",
     .tooltipZh = "回到配置里的 [font] 字号，不写回配置文件。"},

    // ----- [update] --------------------------------------------------------
    {.section = "update",
     .key = "check",
     .kind = ConfigValueKind::Bool,
     .boolField = &Config::updateCheck,
     .valueError = "expected true/false for {name}",
     .tab = SettingsTab::Update,
     .group = SettingsGroup::Update,
     .panelOrder = 0,
     .widget = SettingsWidget::Checkbox,
     .labelEn = "Check for updates automatically",
     .labelZh = "自动检查更新",
     .tooltipEn = "Check the release manifest once a day in the background; "
                  "manual checks stay available when this is off.",
     .tooltipZh = "每天在后台检查一次发布清单；关闭后仍可手动检查。"},
    {.section = "update",
     .key = "url",
     .kind = ConfigValueKind::String,
     .special = ConfigSpecial::UpdateUrl,
     .stringField = &Config::updateUrl,
     .valueError = "expected an https:// URL or empty string for {name}",
     .tab = SettingsTab::Update,
     .group = SettingsGroup::Update,
     .panelOrder = 1,
     .widget = SettingsWidget::Input,
     .labelEn = "Update manifest URL",
     .labelZh = "更新清单地址",
     .tooltipEn = "Update manifest URL (must use https://; empty uses the "
                  "built-in GitHub Release manifest).",
     .tooltipZh = "更新清单地址（必须使用 https://；留空使用内置 GitHub "
                  "Release 清单）。"},

    // ----- [theme] ---------------------------------------------------------
    {.section = "theme",
     .key = "name",
     .kind = ConfigValueKind::String,
     .special = ConfigSpecial::ThemeName,
     .stringField = &Config::themeName,
     .valueError = "expected a quoted string for {name}",
     .tab = SettingsTab::Appearance,
     .group = SettingsGroup::Theme,
     .panelOrder = 5,
     .widget = SettingsWidget::ThemePicker,
     .labelEn = "Theme",
     .labelZh = "主题"},
    {.section = "theme",
     .key = "file",
     .kind = ConfigValueKind::String,
     .special = ConfigSpecial::ThemeFile,
     .stringField = &Config::themeFile,
     .valueError = "expected a quoted string for {name}",
     .tab = SettingsTab::Appearance,
     .group = SettingsGroup::Theme,
     .panelOrder = 6,
     .widget = SettingsWidget::ThemeFileInfo,
     .labelEn = "Theme file",
     .labelZh = "主题文件"},
    {.section = "theme",
     .key = "background",
     .kind = ConfigValueKind::Color,
     .colorField = &Theme::defaultBg,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}"},
    {.section = "theme",
     .key = "foreground",
     .kind = ConfigValueKind::Color,
     .colorField = &Theme::defaultFg,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}"},
    {.section = "theme",
     .key = "cursor",
     .kind = ConfigValueKind::Color,
     .colorField = &Theme::cursor,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}"},
    {.section = "theme",
     .key = "selection",
     .kind = ConfigValueKind::Color,
     .colorField = &Theme::selection,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}"},
    {.section = "theme",
     .key = "palette",
     .kind = ConfigValueKind::ColorArray,
     .valueError = "expected an array of \"#RRGGBB\" strings for {name}"},

    // ----- [colors.*] load-only aliases (pasted Alacritty blocks) ----------
    {.section = "colors.primary",
     .key = "background",
     .kind = ConfigValueKind::Color,
     .colorField = &Theme::defaultBg,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.primary",
     .key = "foreground",
     .kind = ConfigValueKind::Color,
     .colorField = &Theme::defaultFg,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.cursor",
     .key = "cursor",
     .kind = ConfigValueKind::Color,
     .colorField = &Theme::cursor,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.selection",
     .key = "background",
     .kind = ConfigValueKind::Color,
     .colorField = &Theme::selection,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.normal",
     .key = "black",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 0,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.normal",
     .key = "red",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 1,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.normal",
     .key = "green",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 2,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.normal",
     .key = "yellow",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 3,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.normal",
     .key = "blue",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 4,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.normal",
     .key = "magenta",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 5,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.normal",
     .key = "cyan",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 6,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.normal",
     .key = "white",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 7,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.bright",
     .key = "black",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 8,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.bright",
     .key = "red",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 9,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.bright",
     .key = "green",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 10,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.bright",
     .key = "yellow",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 11,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.bright",
     .key = "blue",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 12,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.bright",
     .key = "magenta",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 13,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.bright",
     .key = "cyan",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 14,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
    {.section = "colors.bright",
     .key = "white",
     .kind = ConfigValueKind::Color,
     .paletteIndex = 15,
     .colorSentinels = true,
     .valueError = "expected \"#RRGGBB\" or \"#RRGGBBAA\" for {name}",
     .syntaxError = "expected a quoted colour for {name}",
     .emitInDiff = false},
};

// ---------------------------------------------------------------------------
// Completeness checks: a Config member that can be edited but has no row here
// fails the build, not just the tests.
// ---------------------------------------------------------------------------

constexpr bool hasPaletteDescriptor() {
    for (const ConfigKey& key : kConfigKeys) {
        if (key.kind == ConfigValueKind::ColorArray) return true;
    }
    return false;
}

template <typename T>
constexpr bool hasRootMember(T Config::*member) {
    for (const ConfigKey& key : kConfigKeys) {
        if constexpr (std::is_same_v<T, int>) {
            if (key.intField == member) return true;
        } else if constexpr (std::is_same_v<T, float>) {
            if (key.floatField == member) return true;
        } else if constexpr (std::is_same_v<T, bool>) {
            if (key.boolField == member) return true;
        } else if constexpr (std::is_same_v<T, std::string>) {
            if (key.stringField == member) return true;
        }
    }
    return false;
}

template <typename T>
constexpr bool hasWindowMember(T WindowSpec::*member) {
    for (const ConfigKey& key : kConfigKeys) {
        if constexpr (std::is_same_v<T, int>) {
            if (key.windowIntField == member) return true;
        } else if constexpr (std::is_same_v<T, float>) {
            if (key.windowFloatField == member) return true;
        } else if constexpr (std::is_same_v<T, bool>) {
            if (key.windowBoolField == member) return true;
        }
    }
    return false;
}

template <typename T>
constexpr bool hasAnimationMember(T AnimationSpec::*member) {
    for (const ConfigKey& key : kConfigKeys) {
        if constexpr (std::is_same_v<T, int>) {
            if (key.animationIntField == member) return true;
        } else if constexpr (std::is_same_v<T, bool>) {
            if (key.animationBoolField == member) return true;
        }
    }
    return false;
}

template <typename T>
constexpr bool hasFontMember(T FontSpec::*member) {
    for (const ConfigKey& key : kConfigKeys) {
        if constexpr (std::is_same_v<T, int>) {
            if (key.fontIntField == member) return true;
        } else if constexpr (std::is_same_v<T, float>) {
            if (key.fontFloatField == member) return true;
        } else if constexpr (std::is_same_v<T, std::string>) {
            if (key.fontStringField == member) return true;
        }
    }
    return false;
}

template <typename T>
constexpr bool hasUiFontMember(T UiFontSpec::*member) {
    for (const ConfigKey& key : kConfigKeys) {
        if constexpr (std::is_same_v<T, int>) {
            if (key.uiFontIntField == member) return true;
        } else if constexpr (std::is_same_v<T, std::string>) {
            if (key.uiFontStringField == member) return true;
        }
    }
    return false;
}

constexpr bool hasThemeColor(Color Theme::*member) {
    for (const ConfigKey& key : kConfigKeys) {
        if (key.colorField == member) return true;
    }
    return false;
}

static_assert(std::size(kConfigKeys) == 100,
              "update the config schema table-size check when adding a key");

static_assert(hasRootMember(&Config::updateCheck));
static_assert(hasRootMember(&Config::updateUrl));
static_assert(hasRootMember(&Config::configVersion));
static_assert(hasRootMember(&Config::hideDelayMs));
static_assert(hasRootMember(&Config::scrollbackBytes));
static_assert(hasRootMember(&Config::paddingPx));
static_assert(hasRootMember(&Config::tabBarHeightPx));
static_assert(hasRootMember(&Config::prewarm));
static_assert(hasRootMember(&Config::hideOnFocusLoss));
static_assert(hasRootMember(&Config::quitOnShellExit));
static_assert(hasRootMember(&Config::cursorBlink));
static_assert(hasRootMember(&Config::copyOnSelect));
static_assert(hasRootMember(&Config::notifications));
static_assert(hasRootMember(&Config::macOptionAsMeta));
static_assert(hasRootMember(&Config::showTabBar));
static_assert(hasRootMember(&Config::railShow));
static_assert(hasRootMember(&Config::language));
static_assert(hasRootMember(&Config::themeName));
static_assert(hasRootMember(&Config::themeFile));
static_assert(hasRootMember(&Config::hotkey));
static_assert(hasRootMember(&Config::shell));
static_assert(hasRootMember(&Config::keyScrollUp));
static_assert(hasRootMember(&Config::keyScrollDown));
static_assert(hasRootMember(&Config::keyPageUp));
static_assert(hasRootMember(&Config::keyPageDown));
static_assert(hasRootMember(&Config::keyScrollTop));
static_assert(hasRootMember(&Config::keyScrollBottom));
static_assert(hasRootMember(&Config::keyCopy));
static_assert(hasRootMember(&Config::keyPaste));
static_assert(hasRootMember(&Config::keySettings));
static_assert(hasRootMember(&Config::keyNewTab));
static_assert(hasRootMember(&Config::keyCloseTab));
static_assert(hasRootMember(&Config::keySearch));
static_assert(hasRootMember(&Config::keyNextTab));
static_assert(hasRootMember(&Config::keyPrevTab));
static_assert(hasRootMember(&Config::keyFontZoomIn));
static_assert(hasRootMember(&Config::keyFontZoomOut));
static_assert(hasRootMember(&Config::keyFontZoomReset));
static_assert(hasRootMember(&Config::keyTogglePaneZoom));
static_assert(hasRootMember(&Config::keyToggleZoom));
static_assert(hasRootMember(&Config::keyMinimizeWindow));
static_assert(hasRootMember(&Config::keyHideWindow));
static_assert(hasRootMember(&Config::keyQuitApp));
static_assert(hasRootMember(&Config::keyClearScreen));

static_assert(hasWindowMember(&WindowSpec::widthPx));
static_assert(hasWindowMember(&WindowSpec::heightPx));
static_assert(hasWindowMember(&WindowSpec::marginPx));
static_assert(hasWindowMember(&WindowSpec::screenPaddingPx));
static_assert(hasWindowMember(&WindowSpec::cornerRadiusPx));
static_assert(hasWindowMember(&WindowSpec::opacity));
static_assert(hasWindowMember(&WindowSpec::alwaysOnTop));
static_assert(hasWindowMember(&WindowSpec::shadow));

static_assert(hasAnimationMember(&AnimationSpec::durationMs));
static_assert(hasAnimationMember(&AnimationSpec::enabled));
// The enum hook table must stay in step with AnimationStyle: the spellings
// live in kAnimationValues, the ordinals in the enum.
static_assert(std::size(kAnimationValues) == 6,
              "animation table must cover every AnimationStyle");
static_assert(std::to_underlying(AnimationStyle::Auto) == 0 &&
              std::to_underlying(AnimationStyle::Fade) == 1 &&
              std::to_underlying(AnimationStyle::Scale) == 2 &&
              std::to_underlying(AnimationStyle::Slide) == 3 &&
              std::to_underlying(AnimationStyle::Wipe) == 4 &&
              std::to_underlying(AnimationStyle::Crt) == 5);

static_assert(hasFontMember(&FontSpec::px));
static_assert(hasFontMember(&FontSpec::lineHeight));
static_assert(hasFontMember(&FontSpec::path));

static_assert(hasUiFontMember(&UiFontSpec::px));
static_assert(hasUiFontMember(&UiFontSpec::path));

static_assert(hasThemeColor(&Theme::defaultBg));
static_assert(hasThemeColor(&Theme::defaultFg));
static_assert(hasThemeColor(&Theme::cursor));
static_assert(hasThemeColor(&Theme::selection));
static_assert(hasPaletteDescriptor());

}  // namespace

std::span<const ConfigKey> configKeys() { return kConfigKeys; }

const ConfigKey* findConfigKey(std::string_view name) {
    for (const ConfigKey& key : kConfigKeys) {
        const std::string_view section(key.section);
        const std::string_view shortKey(key.key);
        if (name.size() != section.size() + 1 + shortKey.size()) continue;
        if (!name.starts_with(section)) continue;
        if (name[section.size()] != '.') continue;
        if (name.substr(section.size() + 1) != shortKey) continue;
        return &key;
    }
    return nullptr;
}

const ConfigKey* findConfigKey(std::string_view section,
                               std::string_view key) {
    for (const ConfigKey& entry : kConfigKeys) {
        if (section == entry.section && key == entry.key) return &entry;
    }
    return nullptr;
}

std::size_t configKeyIndex(const ConfigKey& key) {
    const auto keys = configKeys();
    return static_cast<std::size_t>(&key - keys.data());
}

std::string configKeyName(const ConfigKey& key) {
    return std::string(key.section) + "." + key.key;
}

const Config& defaultConfig() {
    // A default-constructed Config is the single source of defaults: App's
    // binding fallbacks and the settings panel read from here instead of
    // repeating literals. Config::load additionally starts the theme from
    // makeDefaultTheme() so the 6x6x6 cube exists; the four base colours are
    // the same values as here.
    static const Config defaults{};
    return defaults;
}

std::string ConfigKey::defaultValueText() const {
    return renderConfigValue(defaultConfig(), *this);
}

std::string renderConfigValue(const Config& cfg, const ConfigKey& key) {
    switch (key.kind) {
        case ConfigValueKind::String: {
            const std::string* value = stringTarget(cfg, key);
            return quoteStr(value ? *value : std::string());
        }
        case ConfigValueKind::Int: {
            const int* value = intTarget(cfg, key);
            return value ? std::to_string(*value) : std::string("0");
        }
        case ConfigValueKind::Float: {
            const float* value = floatTarget(cfg, key);
            if (!value) return "0";
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.3g",
                          static_cast<double>(*value));
            return buf;
        }
        case ConfigValueKind::Bool: {
            const bool* value = boolTarget(cfg, key);
            return (value && *value) ? "true" : "false";
        }
        case ConfigValueKind::Enum: {
            if (!key.enumGet) return "\"\"";
            const ConfigEnumValue* entry = enumEntry(key, key.enumGet(cfg));
            return quoteStr(entry ? entry->name : std::string());
        }
        case ConfigValueKind::Color: {
            const Color* value = colorTarget(cfg, key);
            return value ? colorStr(*value, cfg.theme) : "\"#000000\"";
        }
        case ConfigValueKind::ColorArray:
            return paletteStr(cfg.theme);
    }
    std::unreachable();
}

bool configValueEquals(const Config& a, const Config& b,
                       const ConfigKey& key) {
    switch (key.kind) {
        case ConfigValueKind::String: {
            const std::string* left = stringTarget(a, key);
            const std::string* right = stringTarget(b, key);
            return left && right && *left == *right;
        }
        case ConfigValueKind::Int: {
            const int* left = intTarget(a, key);
            const int* right = intTarget(b, key);
            return left && right && *left == *right;
        }
        case ConfigValueKind::Float: {
            const float* left = floatTarget(a, key);
            const float* right = floatTarget(b, key);
            return left && right && *left == *right;
        }
        case ConfigValueKind::Bool: {
            const bool* left = boolTarget(a, key);
            const bool* right = boolTarget(b, key);
            return left && right && *left == *right;
        }
        case ConfigValueKind::Enum:
            return key.enumGet && key.enumGet(a) == key.enumGet(b);
        case ConfigValueKind::Color: {
            const Color* left = colorTarget(a, key);
            const Color* right = colorTarget(b, key);
            return left && right && *left == *right;
        }
        case ConfigValueKind::ColorArray: {
            for (int i = 0; i < kThemePaletteSize; ++i) {
                if (a.theme.palette[i] != b.theme.palette[i]) return false;
            }
            return true;
        }
    }
    std::unreachable();
}

bool configKeyDiffers(const Config& next, const Config& base,
                      const ConfigKey& key, bool themeBaseChanged) {
    // A base theme switch must rewrite the palette and the four base colours
    // even when they happen to equal the snapshot: reload starts from the
    // default preset and "Custom" (empty name) has nothing else to restore
    // them from.
    if (themeBaseChanged && key.emitInDiff &&
        (key.kind == ConfigValueKind::Color ||
         key.kind == ConfigValueKind::ColorArray)) {
        return true;
    }
    return !configValueEquals(next, base, key);
}

const std::vector<const ConfigKey*>& settingsKeys(SettingsTab tab) {
    static const std::array<std::vector<const ConfigKey*>,
                            std::to_underlying(SettingsTab::Count)>
        rows = [] {
            std::array<std::vector<const ConfigKey*>,
                       std::to_underlying(SettingsTab::Count)>
                out;
            for (const ConfigKey& key : kConfigKeys) {
                if (key.widget == SettingsWidget::None) continue;
                if (key.tab == SettingsTab::None) continue;
                if (key.panelOrder < 0) continue;
#if !defined(__APPLE__)
                // The key still loads and diffs here (configs stay portable);
                // it is just not a control that does anything on this host.
                if (key.macOnly) continue;
#endif
                out[std::to_underlying(key.tab)].push_back(&key);
            }
            for (std::vector<const ConfigKey*>& list : out) {
                std::sort(list.begin(), list.end(),
                          [](const ConfigKey* a, const ConfigKey* b) {
                              return a->panelOrder < b->panelOrder;
                          });
            }
            return out;
        }();
    const auto index = static_cast<std::size_t>(std::to_underlying(tab));
    if (index >= rows.size()) return rows[0];
    return rows[index];
}

int* configIntField(Config& cfg, const ConfigKey& key) {
    return intTarget(cfg, key);
}

float* configFloatField(Config& cfg, const ConfigKey& key) {
    return floatTarget(cfg, key);
}

bool* configBoolField(Config& cfg, const ConfigKey& key) {
    return boolTarget(cfg, key);
}

std::string* configStringField(Config& cfg, const ConfigKey& key) {
    return stringTarget(cfg, key);
}

const std::string* configStringField(const Config& cfg, const ConfigKey& key) {
    return stringTarget(cfg, key);
}

bool applyConfigValue(Config& cfg, const ConfigKey& key,
                      const std::string& raw, bool themeFromFile,
                      std::string* error) {
    std::string ignored;
    std::string* err = error ? error : &ignored;
    err->clear();
    const std::string name = configKeyName(key);

    switch (key.special) {
        case ConfigSpecial::ThemeName:
            return applyThemeName(cfg, key, name, raw, themeFromFile, err);
        case ConfigSpecial::ThemeFile: {
            // The pre-scan already loaded the file (or warned and left the
            // preset/default in place). Only syntax errors are reported here.
            std::string text;
            if (!toml::parseQuoted(raw, &text)) {
                *err = formatError(key, "expected a quoted string for {name}",
                                   name);
                return false;
            }
            return true;
        }
        case ConfigSpecial::Language:
            return applyLanguage(cfg, key, name, raw, err);
        case ConfigSpecial::UpdateUrl: {
            std::string text;
            if (!toml::parseQuoted(raw, &text)) {
                *err = formatError(key, "expected a quoted string for {name}",
                                   name);
                return false;
            }
            if (!text.empty() && !isHttpsUrl(text)) {
                *err = formatError(
                    key,
                    key.valueError
                        ? key.valueError
                        : "expected an https:// URL or empty string for {name}",
                    name);
                return false;
            }
            std::string* target = stringTarget(cfg, key);
            if (!target) {
                *err = "internal: no string target for " + name;
                return false;
            }
            *target = std::move(text);
            return true;
        }
        case ConfigSpecial::None:
            break;
    }

    switch (key.kind) {
        case ConfigValueKind::String: {
            std::string text;
            if (!toml::parseQuoted(raw, &text)) {
                *err = formatError(key, "expected a quoted string for {name}",
                                   name);
                return false;
            }
            std::string* target = stringTarget(cfg, key);
            if (!target) {
                *err = "internal: no string target for " + name;
                return false;
            }
            *target = std::move(text);
            return true;
        }
        case ConfigValueKind::Int: {
            long long value = 0;
            if (!toml::parseInt(raw, &value) ||
                !inRange(key, static_cast<double>(value))) {
                *err = formatError(key,
                                   key.valueError
                                       ? key.valueError
                                       : "expected an integer for {name}",
                                   name);
                return false;
            }
            int* target = intTarget(cfg, key);
            if (!target) {
                *err = "internal: no integer target for " + name;
                return false;
            }
            *target = static_cast<int>(value);
            return true;
        }
        case ConfigValueKind::Float: {
            float value = 0.0f;
            if (!toml::parseFloat(raw, &value) ||
                !inRange(key, static_cast<double>(value))) {
                *err = formatError(key,
                                   key.valueError
                                       ? key.valueError
                                       : "expected a number for {name}",
                                   name);
                return false;
            }
            float* target = floatTarget(cfg, key);
            if (!target) {
                *err = "internal: no number target for " + name;
                return false;
            }
            *target = value;
            return true;
        }
        case ConfigValueKind::Bool: {
            bool value = false;
            if (!toml::parseBool(raw, &value)) {
                *err = formatError(key, "expected true/false for {name}", name);
                return false;
            }
            bool* target = boolTarget(cfg, key);
            if (!target) {
                *err = "internal: no boolean target for " + name;
                return false;
            }
            *target = value;
            return true;
        }
        case ConfigValueKind::Enum: {
            std::string text;
            if (!toml::parseQuoted(raw, &text)) {
                *err = formatError(
                    key,
                    key.syntaxError ? key.syntaxError
                                    : "expected a quoted string for {name}",
                    name);
                return false;
            }
            for (int i = 0; i < key.enumCount && key.enumValues; ++i) {
                if (text == key.enumValues[i].name) {
                    key.enumSet(cfg, key.enumValues[i].value);
                    return true;
                }
            }
            *err = formatError(key,
                               key.valueError ? key.valueError
                                              : "invalid {name}",
                               name);
            return false;
        }
        case ConfigValueKind::Color: {
            std::string text;
            if (!toml::parseQuoted(raw, &text)) {
                *err = formatError(
                    key,
                    key.syntaxError ? key.syntaxError : key.valueError,
                    name);
                return false;
            }
            Color* target = colorTarget(cfg, key);
            if (!target) {
                *err = "internal: no colour target for " + name;
                return false;
            }
            if (key.colorSentinels && text == "CellForeground") {
                *target = Color::defaultFg();
                return true;
            }
            if (key.colorSentinels && text == "CellBackground") {
                *target = Color::defaultBg();
                return true;
            }
            uint32_t rgb = 0;
            if (!toml::parseHexColor(text, &rgb)) {
                *err = formatError(key, key.valueError, name);
                return false;
            }
            *target = Color::rgb(static_cast<uint8_t>((rgb >> 16) & 0xFFu),
                                 static_cast<uint8_t>((rgb >> 8) & 0xFFu),
                                 static_cast<uint8_t>(rgb & 0xFFu));
            return true;
        }
        case ConfigValueKind::ColorArray:
            return applyColorArray(cfg, key, name, raw, err);
    }
    std::unreachable();
}

}  // namespace pt
