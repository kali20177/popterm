#pragma once

#include <memory>

#include "platform/IPlatform.h"

namespace pt {

// True when this build contains a real Linux tray backend, i.e. libdbus-1 was
// found at configure time. False means createLinuxTray() returns a documented
// no-op and PlatformCapabilities::tray stays false.
bool linuxTrayCompiledIn();

// Creates the Linux tray. With libdbus-1 this is a StatusNotifierItem
// (org.kde.StatusNotifierItem + com.canonical.dbusmenu, registered with the
// org.kde.StatusNotifierWatcher); without it the result is a no-op that logs
// the missing build dependency once.
std::unique_ptr<ITray> createLinuxTray();

}  // namespace pt
