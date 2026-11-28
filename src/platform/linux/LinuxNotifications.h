#pragma once

#include <string_view>

namespace pt {

// True when this build contains the D-Bus notification backend, i.e. libdbus-1
// was found at configure time. False means sendLinuxNotification() always
// returns false and PlatformCapabilities::notifications stays false; the
// application then flashes the window instead.
bool linuxNotificationsCompiledIn();

// Submits one org.freedesktop.Notifications.Notify call on the session bus.
// Returns false when the session bus or a notification daemon is unreachable,
// so the caller degrades to a window flash. The bus connection is cached for
// the process lifetime.
bool sendLinuxNotification(std::string_view title, std::string_view body);

}  // namespace pt
