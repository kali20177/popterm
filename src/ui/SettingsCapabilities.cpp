#include "ui/SettingsCapabilities.h"

#include <string_view>

#include "app/ConfigSchema.h"

namespace pt {
namespace {

void appendNote(SettingsRowGate& gate, std::string_view en,
                std::string_view zh) {
    auto append = [](std::string& base, std::string_view note) {
        if (note.empty()) return;
        if (!base.empty()) base += "\n\n";
        base += note;
    };
    append(gate.tooltipEn, en);
    append(gate.tooltipZh, zh);
}

bool isKey(const ConfigKey& key, std::string_view section,
           std::string_view name) {
    return std::string_view(key.section) == section &&
           std::string_view(key.key) == name;
}

}  // namespace

SettingsRowGate settingsRowGate(const ConfigKey& key,
                                const SettingsCapabilities& caps) {
    SettingsRowGate gate;
    if (key.tooltipEn) gate.tooltipEn = key.tooltipEn;
    if (key.tooltipZh) gate.tooltipZh = key.tooltipZh;

    if (isKey(key, "window", "placement") && !caps.nativePlacement) {
        // Placement still matters on Wayland: it chooses the slide direction.
        // Explain that instead of hiding the control.
        appendNote(gate,
                   "Plain Wayland: the compositor decides the window position. "
                   "This setting still changes the slide direction for "
                   "animation = \"slide\" (and the edge slide of auto); it "
                   "does not move the resting window.",
                   "纯 Wayland：窗口位置由合成器决定。此设置仍会影响 "
                   "animation = \"slide\" 的滑入方向（以及 auto 的边缘滑入"
                   "方向），但不会改变窗口的停靠位置。");
    } else if (isKey(key, "window", "always_on_top") && !caps.alwaysOnTop) {
        gate.enabled = false;
        appendNote(gate,
                   "Unavailable on plain Wayland: xdg-shell has no "
                   "always-on-top request. The value is kept in the config "
                   "and takes effect on X11, XWayland and macOS.",
                   "纯 Wayland 下不可用：xdg-shell 没有置顶请求。这个值仍会"
                   "保存到配置，在 X11、XWayland 和 macOS 上生效。");
    } else if (isKey(key, "window", "shadow") && !caps.windowChrome) {
        gate.enabled = false;
        appendNote(gate,
                   "Unavailable on this platform: the native window shadow is "
                   "provided by macOS window chrome. Linux lets the compositor "
                   "decide the shadow, so this value is ignored there.",
                   "当前平台不支持：窗口投影由 macOS 原生窗口层提供；Linux "
                   "上由合成器决定阴影，此设置不生效。");
    } else if (isKey(key, "window", "corner_radius") &&
               !caps.windowChrome && !caps.rendererWindowEffects) {
        gate.enabled = false;
        appendNote(gate,
                   "Unavailable with the current renderer: rounded corners "
                   "need custom blend support for the corner masks, which the "
                   "SDL software renderer does not provide.",
                   "当前渲染器不支持：圆角遮罩需要自定义混合模式，SDL 软件"
                   "渲染器没有这项能力。");
    } else if (isKey(key, "window", "opacity") && !caps.windowAlpha &&
               !caps.rendererWindowEffects) {
        gate.enabled = false;
        appendNote(gate,
                   "Unavailable here: the compositor has no per-window alpha "
                   "and the current SDL renderer cannot apply opacity in-app "
                   "(no custom blend support).",
                   "当前环境无法生效：合成器没有逐窗口 alpha，当前 SDL "
                   "渲染器也不支持应用内整帧透明所需的混合模式。");
    } else if (isKey(key, "term", "notifications") && !caps.notifications) {
        // The switch stays meaningful: off silences alerts completely, on
        // falls back to the visible reminder.
        appendNote(gate,
                   "No notification backend is available on this platform: "
                   "the switch still controls whether alerts fall back to the "
                   "in-app attention border and best-effort window flash; off "
                   "silences them completely.",
                   "当前平台没有通知后端：此开关仍决定是否退回应用内提醒边框"
                   "并尝试平台闪窗；关闭后完全静默。");
    } else if (isKey(key, "term", "bell") && !caps.audibleBell) {
        appendNote(gate,
                   "No audible bell path is available on this platform: "
                   "selecting audible falls back to the in-app attention "
                   "border and logs a one-time warning.",
                   "当前平台没有可用的声音路径：选择 audible 会退回应用内提醒"
                   "边框并记一次警告。");
    }
    return gate;
}

}  // namespace pt
