#include "core/UrlDetect.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace pt {
namespace {

// One visible codepoint with the display columns it owns. The row's cell index
// is its display column, so a wide cell's left half at column x spans
// [x, x + 1]; its isWideRight() neighbour is skipped because this unit already
// covers it.
struct DisplayUnit {
    int startCol = 0;
    int endCol = 0;
    uint32_t cp = 0;
};

bool isAsciiAlnum(uint32_t cp) {
    return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') ||
           (cp >= 'a' && cp <= 'z');
}

// RFC 3986 reserved + unreserved + '%'. Characters outside this set end a run;
// whitespace and controls do too because they must never become part of a link.
bool isAsciiUrlPunct(uint32_t cp) {
    switch (cp) {
        case '-':
        case '.':
        case '_':
        case '~':
        case ':':
        case '/':
        case '?':
        case '#':
        case '[':
        case ']':
        case '@':
        case '!':
        case '$':
        case '&':
        case '\'':
        case '(':
        case ')':
        case '*':
        case '+':
        case ',':
        case ';':
        case '=':
        case '%':
            return true;
        default:
            return false;
    }
}

bool isControl(uint32_t cp) {
    return cp < 0x20u || (cp >= 0x7Fu && cp < 0xA0u) ||
           (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu;
}

bool isUnicodeSpace(uint32_t cp) {
    return cp == 0x00A0u || cp == 0x1680u ||
           (cp >= 0x2000u && cp <= 0x200Au) || cp == 0x2028u ||
           cp == 0x2029u || cp == 0x202Fu || cp == 0x205Fu || cp == 0x3000u ||
           cp == 0xFEFFu;
}

// A URL run admits RFC 3986 characters plus every non-ASCII codepoint (an
// internationalised path or host), but never whitespace or controls.
bool isUrlCodepoint(uint32_t cp) {
    if (cp < 0x80u) return isAsciiAlnum(cp) || isAsciiUrlPunct(cp);
    return !isControl(cp) && !isUnicodeSpace(cp);
}

std::vector<DisplayUnit> rowUnits(std::span<const Cell> row) {
    std::vector<DisplayUnit> units;
    units.reserve(row.size());
    for (size_t x = 0; x < row.size(); ++x) {
        const Cell& cell = row[x];
        // Wide-cell right halves carry no codepoint, and zero-width cells own
        // no column; the left half already spans both columns.
        if (cell.isWideRight() || cell.width() == 0) continue;
        const int width = cell.width() >= 2 ? 2 : 1;
        units.push_back(DisplayUnit{static_cast<int>(x),
                                    static_cast<int>(x) + width - 1,
                                    cell.cp});
    }
    return units;
}

void appendUtf8(std::string& out, uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFFu) return;
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

char asciiLower(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') {
        return static_cast<char>(cp + ('a' - 'A'));
    }
    return static_cast<char>(cp);
}

bool startsWithNoCase(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        if (asciiLower(static_cast<unsigned char>(text[i])) != prefix[i]) {
            return false;
        }
    }
    return true;
}

struct SchemeMatch {
    size_t length = 0;
};

// Matches a scheme at `pos`. "https://" is listed before "http://" so the
// longer spelling wins; schemes and the bare "www." form are case-insensitive.
SchemeMatch matchSchemeAt(const std::vector<DisplayUnit>& units, size_t pos,
                          size_t runEnd) {
    static constexpr std::string_view kSchemes[] = {
        "https://", "http://", "file://", "ftp://", "www.",
    };

    for (const std::string_view scheme : kSchemes) {
        if (pos + scheme.size() > runEnd) continue;
        bool match = true;
        for (size_t i = 0; i < scheme.size(); ++i) {
            const uint32_t cp = units[pos + i].cp;
            if (cp >= 0x80u || asciiLower(cp) != scheme[i]) {
                match = false;
                break;
            }
        }
        if (match) return SchemeMatch{scheme.size()};
    }
    return {};
}

// A scheme must not be glued to a host/path character. This keeps
// "nothttp://x" from matching at "http", while punctuation such as '(' or ','
// still lets a link follow inline text.
bool isSchemeBoundary(const std::vector<DisplayUnit>& units, size_t pos,
                      size_t runStart) {
    if (pos == runStart) return true;
    const uint32_t prev = units[pos - 1].cp;
    if (isAsciiAlnum(prev)) return false;
    switch (prev) {
        case '-':
        case '.':
        case '_':
        case '~':
        case '%':
        case '/':
            return false;
        default:
            return true;
    }
}

bool isPlainTrailingPunctuation(uint32_t cp) {
    switch (cp) {
        case '.':
        case ',':
        case ';':
        case ':':
        case '!':
        case '?':
        case '\'':
        case '"':
            return true;
        default:
            return false;
    }
}

// True when [begin, end) contains an opening bracket that the closing bracket
// at `end` would balance. A balanced trail is part of the URL (Wikipedia's
// "Foo_(bar)"), an unbalanced one is the punctuation wrapped around the link.
bool hasUnmatchedOpener(const std::vector<DisplayUnit>& units, size_t begin,
                        size_t end, uint32_t open, uint32_t close) {
    int balance = 0;
    for (size_t i = begin; i < end; ++i) {
        if (units[i].cp == open) {
            ++balance;
        } else if (units[i].cp == close) {
            --balance;
        }
    }
    return balance > 0;
}

size_t trimTrailing(const std::vector<DisplayUnit>& units, size_t begin,
                    size_t end) {
    while (end > begin) {
        const uint32_t cp = units[end - 1].cp;
        if (isPlainTrailingPunctuation(cp)) {
            --end;
            continue;
        }
        if (cp == ')' && !hasUnmatchedOpener(units, begin, end - 1, '(', ')')) {
            --end;
            continue;
        }
        if (cp == ']' && !hasUnmatchedOpener(units, begin, end - 1, '[', ']')) {
            --end;
            continue;
        }
        if (cp == '}' && !hasUnmatchedOpener(units, begin, end - 1, '{', '}')) {
            --end;
            continue;
        }
        break;
    }
    return end;
}

std::string buildText(const std::vector<DisplayUnit>& units, size_t begin,
                      size_t end) {
    std::string text;
    text.reserve((end - begin) * 2);
    for (size_t i = begin; i < end; ++i) {
        appendUtf8(text, units[i].cp);
    }
    return text;
}

}  // namespace

std::string linkifiableUrl(std::string_view url) {
    if (startsWithNoCase(url, "www.")) {
        std::string out = "https://";
        out.append(url);
        return out;
    }
    if (startsWithNoCase(url, "http://") || startsWithNoCase(url, "https://") ||
        startsWithNoCase(url, "file://") || startsWithNoCase(url, "ftp://")) {
        return std::string(url);
    }
    return {};
}

std::vector<UrlSpan> findUrls(std::span<const Cell> row) {
    std::vector<UrlSpan> urls;
    const std::vector<DisplayUnit> units = rowUnits(row);
    if (units.empty()) return urls;

    size_t i = 0;
    while (i < units.size()) {
        if (!isUrlCodepoint(units[i].cp)) {
            ++i;
            continue;
        }

        // Maximal run of URL characters. A skipped zero-width cell leaves a
        // column gap and therefore also ends the run.
        const size_t runStart = i;
        size_t runEnd = i + 1;
        while (runEnd < units.size() &&
               units[runEnd].startCol == units[runEnd - 1].endCol + 1 &&
               isUrlCodepoint(units[runEnd].cp)) {
            ++runEnd;
        }

        size_t pos = runStart;
        while (pos < runEnd) {
            const SchemeMatch scheme = matchSchemeAt(units, pos, runEnd);
            if (scheme.length == 0 ||
                !isSchemeBoundary(units, pos, runStart)) {
                ++pos;
                continue;
            }

            const size_t bodyStart = pos + scheme.length;
            // A closing bracket at depth zero ends the candidate. Without
            // this "(http://a)(https://b)" would become one giant link; an
            // IPv6 literal's brackets stay balanced and are kept.
            size_t end = bodyStart;
            int parens = 0;
            int brackets = 0;
            int braces = 0;
            while (end < runEnd) {
                const uint32_t cp = units[end].cp;
                if (cp == ')' && parens == 0) break;
                if (cp == ']' && brackets == 0) break;
                if (cp == '}' && braces == 0) break;
                if (cp == '(') {
                    ++parens;
                } else if (cp == ')') {
                    --parens;
                } else if (cp == '[') {
                    ++brackets;
                } else if (cp == ']') {
                    --brackets;
                } else if (cp == '{') {
                    ++braces;
                } else if (cp == '}') {
                    --braces;
                }
                ++end;
            }
            end = trimTrailing(units, bodyStart, end);

            if (end > bodyStart) {
                // Keep the displayed spelling here; linkifiableUrl() adds the
                // https:// prefix for a bare www. address at open time.
                urls.push_back(UrlSpan{units[pos].startCol,
                                       units[end - 1].endCol,
                                       buildText(units, pos, end)});
            }
            // Continue after the accepted candidate: a scheme embedded in a
            // longer URL must not be reported as a second link.
            pos = end > pos ? end : pos + 1;
        }
        i = runEnd;
    }
    return urls;
}

std::optional<UrlSpan> urlAt(std::span<const Cell> row, int col) {
    if (col < 0) return std::nullopt;
    for (const UrlSpan& span : findUrls(row)) {
        if (col >= span.startCol && col <= span.endCol) return span;
    }
    return std::nullopt;
}

}  // namespace pt
