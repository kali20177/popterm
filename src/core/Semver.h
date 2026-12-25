// Numeric version comparison for the update check.
//
// Release versions are dot-separated decimal segments ("0.0.3", "0.0.10").
// Segments are compared numerically, with missing trailing segments treated as
// zero, so a manifest can never be mistaken for newer because of a string
// comparison.
#pragma once

#include <string_view>

namespace pt {

// True for a dot-separated sequence of one or more non-empty decimal segments
// (e.g. "0.0.3", "1.2", "2026.12.25"). A leading "v" is not accepted.
bool isValidNumericVersion(std::string_view version);

// Compares two valid numeric versions: negative when a < b, zero when equal,
// positive when a > b. Callers should validate with isValidNumericVersion
// first; invalid input compares as equal.
int compareVersions(std::string_view a, std::string_view b);

// True when `candidate` is a valid version strictly newer than `current`.
// Invalid input is never newer (the check treats it as up to date).
bool isNewerVersion(std::string_view candidate, std::string_view current);

}  // namespace pt
