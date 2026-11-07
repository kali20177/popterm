// URL detection for a terminal display row.
//
// Pure core code: no SDL and no renderer, so the rules that decide what counts
// as a link are testable without a window. App asks urlAt() for the cell under
// the pointer; the result carries display columns for the hover underline and
// the detected text to open.
//
// Rules: `http://`, `https://`, `file://` and `ftp://` compare case-
// insensitively, as does a bare `www.` prefix. Runs admit RFC 3986 characters
// plus any non-ASCII codepoint; leading `(`, `[`, `<` or `"` and trailing
// `.,;:!?)]}'"` (or an unbalanced closing bracket) are treated as surrounding
// punctuation, not part of the link. Whitespace, control characters and runs
// too short to have a body never produce a link.
#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/Types.h"

namespace pt {

// One URL found on a display row. Columns are inclusive display cell columns;
// a wide (CJK) cell covers both of its halves. `url` is the matched text as it
// appears on screen; pass it through linkifiableUrl() before opening (a bare
// `www.` address needs the `https://` prefix).
struct UrlSpan {
    int startCol = 0;
    int endCol = 0;
    std::string url;

    friend bool operator==(const UrlSpan&, const UrlSpan&) = default;
};

// Returns the URL whose display columns contain `col`, or nullopt when that
// cell is not part of a recognizable URL.
std::optional<UrlSpan> urlAt(std::span<const Cell> row, int col);

// All URLs on `row`, left to right. Exposed for tests and for callers that
// need every link; App only asks for the one under the pointer.
std::vector<UrlSpan> findUrls(std::span<const Cell> row);

// Turns a detected URL into the address to hand to the system browser. A bare
// `www.` address gets the `https://` prefix; an explicit http/https/ftp/file
// address is returned unchanged (path case is preserved); anything else yields
// an empty string. The scheme/prefix comparison is ASCII-case-insensitive.
std::string linkifiableUrl(std::string_view url);

}  // namespace pt
