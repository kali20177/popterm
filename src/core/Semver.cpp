#include "core/Semver.h"

#include <cstddef>

namespace pt {
namespace {

// Returns the next segment and advances *cursor. An empty segment is skipped
// as zero so missing trailing segments compare equal to explicit zeros.
bool nextSegment(std::string_view version, std::size_t* cursor,
                 std::string_view* segment) {
    if (*cursor >= version.size()) {
        *segment = {};
        return false;
    }
    const std::size_t dot = version.find('.', *cursor);
    if (dot == std::string_view::npos) {
        *segment = version.substr(*cursor);
        *cursor = version.size();
        return true;
    }
    *segment = version.substr(*cursor, dot - *cursor);
    *cursor = dot + 1;
    return true;
}

int compareSegment(std::string_view a, std::string_view b) {
    while (a.size() > 1 && a.front() == '0') a.remove_prefix(1);
    while (b.size() > 1 && b.front() == '0') b.remove_prefix(1);
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    if (a == b) return 0;
    return a < b ? -1 : 1;
}

}  // namespace

bool isValidNumericVersion(std::string_view version) {
    if (version.empty() || version.size() > 64) return false;
    bool digitInSegment = false;
    for (const char c : version) {
        if (c >= '0' && c <= '9') {
            digitInSegment = true;
        } else if (c == '.') {
            if (!digitInSegment) return false;
            digitInSegment = false;
        } else {
            return false;
        }
    }
    return digitInSegment;
}

int compareVersions(std::string_view a, std::string_view b) {
    if (!isValidNumericVersion(a) || !isValidNumericVersion(b)) return 0;
    std::size_t ai = 0;
    std::size_t bi = 0;
    std::string_view as;
    std::string_view bs;
    for (;;) {
        const bool hasA = nextSegment(a, &ai, &as);
        const bool hasB = nextSegment(b, &bi, &bs);
        if (!hasA && !hasB) return 0;
        const int cmp = compareSegment(hasA ? as : std::string_view("0"),
                                       hasB ? bs : std::string_view("0"));
        if (cmp != 0) return cmp;
    }
}

bool isNewerVersion(std::string_view candidate, std::string_view current) {
    if (!isValidNumericVersion(candidate) ||
        !isValidNumericVersion(current)) {
        return false;
    }
    return compareVersions(candidate, current) > 0;
}

}  // namespace pt
