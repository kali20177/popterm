// One descriptor table for every supported config key.
//
// The loader, the diff/patch round-trip, the App's binding defaults and the
// settings panel all read this table instead of repeating the key list. Adding
// a config key means adding one row here plus the matching Config member; the
// table drives
//
//   * Config::load   (typed parsing, range checks, exact error text),
//   * Config::diff   (which values to emit and how to render them),
//   * Config defaults (defaultConfig() is a default-constructed Config),
//   * SettingsWindow (seed/write-back loops, widget kind, labels, ranges),
//   * App::loadBindings (fallback values for invalid hotkeys).
//
// Theme storage is special: the four base colours live in Theme members and
// the 16 ANSI colours in a fixed array. Colour descriptors therefore carry a
// Color Theme::* or a palette index; theme.palette itself is parsed by a
// dedicated ColorArray helper. [colors.*] rows are load-only aliases for
// pasted Alacritty blocks and are not emitted by diff().
#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "app/Config.h"

namespace pt {

enum class ConfigValueKind {
    String,
    Int,
    Float,
    Bool,
    Enum,
    Color,       // one Theme colour; palette entries carry paletteIndex
    ColorArray,  // theme.palette (16 emitted entries, 256 slots)
};

// Load-time behaviour that the value kind alone cannot express.
enum class ConfigSpecial {
    None,
    ThemeName,  // preset slug/name/alias, resolved to the canonical slug
    ThemeFile,  // loaded by the pre-scan; only the syntax is checked here
    Language,   // canonical "auto"/"zh"/"en" plus locale spellings
    UpdateUrl,  // empty or an absolute https:// URL
};

enum class SettingsTab {
    None,
    Appearance,
    Window,
    Terminal,
    Behavior,
    Shortcuts,
    Update,
    Count,
};

// Count sizes the settingsKeys() table; keep it the last enumerator.
static_assert(std::to_underlying(SettingsTab::Count) == 7,
              "SettingsTab::Count must stay the last enumerator");

enum class SettingsGroup {
    None,
    General,
    Font,
    UiFont,
    Theme,
    Layout,
    Placement,
    Animation,
    Appearance,
    TabBar,
    Display,
    Input,
    CommandMarks,
    Clipboard,
    Notifications,
    Scrolling,
    Tabs,
    Panes,
    Window,
    Update,
};

enum class SettingsWidget {
    None,         // loadable/diffable, not shown in the panel
    Input,        // text field
    Checkbox,
    SliderInt,
    SliderFloat,
    Combo,        // enum value table (enumValues)
    Hotkey,       // text field validated by the panel
    FontPicker,   // dropdown of font files found in the font folders
    ScrollbackMb, // int stored as bytes, edited in megabytes
    ThemePicker,  // the preset combo (edits theme.name/theme.file/colours)
    ThemeFileInfo, // read-only "active theme file" row
};

// One choice of an enum-valued key. `name` is the config spelling; the labels
// are what the settings combo shows.
struct ConfigEnumValue {
    const char* name;
    int value;
    const char* labelEn;
    const char* labelZh;
};

// Stable identity for keys that code gates on (settings panel capabilities).
// Display names stay in the section/key strings.
enum class ConfigKeyId {
    None,
    WindowPlacement,
    WindowAlwaysOnTop,
    WindowShadow,
    WindowCornerRadius,
    WindowOpacity,
    TermBell,
    TermNotifications,
};

struct ConfigKey {
    // ---------------------------------------------------------------------
    // Identity and type
    // ---------------------------------------------------------------------
    const char* section = "";
    const char* key = "";
    ConfigKeyId id = ConfigKeyId::None;
    ConfigValueKind kind = ConfigValueKind::String;
    ConfigSpecial special = ConfigSpecial::None;

    // Exactly one accessor below is set, according to kind. Nested members
    // need their own pointer type; pointing at a nested member through
    // Config is not possible with a single member pointer.
    int Config::*intField = nullptr;
    float Config::*floatField = nullptr;
    bool Config::*boolField = nullptr;
    std::string Config::*stringField = nullptr;

    int WindowSpec::*windowIntField = nullptr;
    float WindowSpec::*windowFloatField = nullptr;
    bool WindowSpec::*windowBoolField = nullptr;

    int AnimationSpec::*animationIntField = nullptr;
    bool AnimationSpec::*animationBoolField = nullptr;

    int FontSpec::*fontIntField = nullptr;
    float FontSpec::*fontFloatField = nullptr;
    std::string FontSpec::*fontStringField = nullptr;

    int UiFontSpec::*uiFontIntField = nullptr;
    std::string UiFontSpec::*uiFontStringField = nullptr;

    // Enum keys use hooks because the C++ enum and the config spelling rarely
    // share a numeric value (cursor shape 1..3, placement names).
    int (*enumGet)(const Config&) = nullptr;
    void (*enumSet)(Config&, int) = nullptr;
    const ConfigEnumValue* enumValues = nullptr;
    int enumCount = 0;

    // Colours: a direct Theme member or a palette index (>= 0).
    Color Theme::*colorField = nullptr;
    int paletteIndex = -1;

    // ---------------------------------------------------------------------
    // Validation metadata used by Config::load
    // ---------------------------------------------------------------------
    // Inclusive bounds, except when minInclusive is false (font.line_height
    // requires a value strictly greater than zero).
    double minValue = 0.0;
    double maxValue = 0.0;
    bool minInclusive = true;

    // Accept Alacritty's CellForeground / CellBackground sentinels.
    bool colorSentinels = false;

    // Complete error text; `{name}` is replaced by "section.key". A null
    // value falls back to the generic message for the kind. Keeping the full
    // sentence per row is what preserves the old user-visible error strings.
    const char* valueError = nullptr;
    const char* syntaxError = nullptr;  // unquoted colour input

    // Config::diff emits this key when the value changed. False for
    // [colors.*] aliases, which only exist for pasted theme blocks.
    bool emitInDiff = true;

    // Deprecation: 0 = current. A non-zero value keeps the key loadable but
    // makes Config::load record one warning per key per load.
    // `deprecatedMessage` is appended to the standard sentence ("<key> is
    // deprecated since config version N") and may use "{name}"/"{since}".
    int deprecatedSince = 0;
    const char* deprecatedMessage = nullptr;

    // ---------------------------------------------------------------------
    // Settings panel metadata
    // ---------------------------------------------------------------------
    SettingsTab tab = SettingsTab::None;
    SettingsGroup group = SettingsGroup::None;
    int panelOrder = -1;  // row order inside the tab; -1 = not shown
    // macOS-only row. The loader, validation and diff still accept the key on
    // every platform (config files stay portable); settingsKeys() drops the
    // row elsewhere because the setting has no effect there.
    bool macOnly = false;
    SettingsWidget widget = SettingsWidget::None;
    const char* labelEn = nullptr;
    const char* labelZh = nullptr;
    const char* tooltipEn = nullptr;
    const char* tooltipZh = nullptr;
    double uiMin = 0.0;
    double uiMax = 0.0;
    // Documented granularity of the panel widget. ImGui sliders do not take a
    // step, so this is metadata for future front-ends.
    double uiStep = 1.0;

    // The default for this key, read from the single defaults object.
    std::string defaultValueText() const;
};

// The descriptor table in diff order (which is also the documented config file
// order). Every key accepted by the loader appears here exactly once.
std::span<const ConfigKey> configKeys();

// "section.key" lookup, and a section/key lookup that avoids building the
// dotted name for every parsed line.
const ConfigKey* findConfigKey(std::string_view name);
const ConfigKey* findConfigKey(std::string_view section,
                               std::string_view key);

std::size_t configKeyIndex(const ConfigKey& key);
std::string configKeyName(const ConfigKey& key);

// Defaults live in exactly one place: a default-constructed Config. App and
// SettingsWindow read this instead of repeating literals.
const Config& defaultConfig();

// Renders `key`'s value from `cfg` exactly as Config::diff does.
std::string renderConfigValue(const Config& cfg, const ConfigKey& key);

// Panel rows for a tab in display order (panelOrder). Built once.
const std::vector<const ConfigKey*>& settingsKeys(SettingsTab tab);

// Mutable accessors for the settings panel. Return nullptr when the
// descriptor does not carry a field of that type.
int* configIntField(Config& cfg, const ConfigKey& key);
float* configFloatField(Config& cfg, const ConfigKey& key);
bool* configBoolField(Config& cfg, const ConfigKey& key);
std::string* configStringField(Config& cfg, const ConfigKey& key);
const std::string* configStringField(const Config& cfg, const ConfigKey& key);

// Applies one parsed "key = value" entry. Returns false and fills *error on
// failure; the target is left untouched (nothing is applied partially).
// `themeFromFile` suppresses [theme] name changes while theme.file is active,
// exactly like the old loader.
bool applyConfigValue(Config& cfg, const ConfigKey& key,
                      const std::string& raw, bool themeFromFile,
                      std::string* error);

// Compares the values behind one descriptor. theme.palette compares the first
// 16 entries; the colour cube is derived on load.
bool configValueEquals(const Config& a, const Config& b, const ConfigKey& key);

// True when Config::diff should emit `key`: a changed value, or a base-theme
// switch that must rewrite the colours/palette even when they are equal.
bool configKeyDiffers(const Config& next, const Config& base,
                      const ConfigKey& key, bool themeBaseChanged);

}  // namespace pt
