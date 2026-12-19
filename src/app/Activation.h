// Pure activation-target and pending-token rules shared by main/App and tests.
//
// The compositor activation token must reach the window the user asked for:
// --settings shows the popup only as a live-preview backdrop, so its token
// targets the settings panel and must never be consumed by the popup. A
// delayed Wayland toplevel keeps its token pending instead of dropping it.
#pragma once

#include <string_view>

#include "platform/IPlatform.h"

namespace pt {

enum class ActivationTarget { None, Popup, Settings };

// Which window a cold-start display command's activation token belongs to.
// "settings" targets the settings panel; "show"/"toggle" target the popup;
// anything else has no display target.
ActivationTarget coldStartActivationTarget(std::string_view initialCommand);

// True for commands that may show a window and may carry an activation token
// (over IPC or from the cold-start environment).
bool commandShowsWindow(std::string_view command);

// True when an activation attempt failed only because the Wayland toplevel is
// not ready yet, so the caller must keep the token and retry on a later tick.
bool keepPendingActivationToken(ActivationOutcome outcome);

}  // namespace pt
