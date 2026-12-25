// HTTPS URL validation shared by the update config and manifest parser.
#pragma once

#include <string_view>

namespace pt {

// True for an absolute https:// URL with a non-empty host and no whitespace or
// control characters. The scheme is matched case-insensitively. Only the
// shape needed for the update feed is checked; DNS/TLS validity is left to the
// HTTP client.
bool isHttpsUrl(std::string_view url);

}  // namespace pt
