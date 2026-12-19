#include "app/Activation.h"

namespace pt {

ActivationTarget coldStartActivationTarget(std::string_view initialCommand) {
    if (initialCommand == "settings") return ActivationTarget::Settings;
    if (initialCommand == "show" || initialCommand == "toggle") {
        return ActivationTarget::Popup;
    }
    return ActivationTarget::None;
}

bool commandShowsWindow(std::string_view command) {
    return command == "show" || command == "toggle" || command == "settings";
}

bool keepPendingActivationToken(ActivationOutcome outcome) {
    return outcome == ActivationOutcome::NotReady;
}

}  // namespace pt
