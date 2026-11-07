#pragma once

#include <memory>

#include "platform/IPlatform.h"

namespace pt {

// Creates the macOS menu-bar tray (NSStatusItem). Construction is cheap and
// does not touch AppKit; the status item is created on the first setVisible()
// or setTitle()/setTooltip() call, which the App makes on the main thread.
std::unique_ptr<ITray> createMacTray();

}  // namespace pt
