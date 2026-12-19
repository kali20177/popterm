// Shared desktop identity for popterm.
//
// The Wayland app_id, the installed desktop entry basename, the notification
// desktop-entry hint and the icon name all use this one string so overview,
// taskbar grouping, notifications and portal shortcuts resolve to the same
// application.
#pragma once

namespace pt {

inline constexpr char kAppName[] = "popterm";
inline constexpr char kAppId[] = "popterm";
inline constexpr char kAppIconName[] = "popterm";

}  // namespace pt
