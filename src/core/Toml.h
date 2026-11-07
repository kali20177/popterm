// Shared scanner for the TOML subset popterm reads.
//
// Config and the Alacritty theme importer used to carry their own copies of
// the same helpers (trim, quote-aware comment stripping, quoted-string
// parsing, multi-line arrays). They drifted apart slowly and every new syntax
// fix had to be made twice. This header is the single implementation: pure
// string handling, no SDL, ImGui or logging dependency, so both callers (and
// the unit tests) can use it.
//
// It deliberately implements a subset: comments, quoted and literal strings
// with backslash escapes, integers, floats, booleans, string arrays spanning
// lines, and [section] headers. It is not a general TOML parser.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pt::toml {

// ASCII whitespace at both ends, like std::isspace in the "C" locale.
std::string trim(std::string_view in);

// Removes a trailing '#' comment, honouring double-quoted strings (with
// escapes) and single-quoted TOML literal strings.
std::string stripComment(std::string_view line);

// Byte offset of the '#' that starts an inline comment, or npos. A '#' inside
// a quoted string is ignored.
std::size_t commentIndex(std::string_view line);

// First '=' outside quoted strings, or npos.
std::size_t findEquals(std::string_view line);

// Splits "key = value" at findEquals and trims both sides. Returns false when
// there is no '='. An empty key/value is returned as-is; the caller decides
// how to report it.
bool splitKeyValue(std::string_view text, std::string* key, std::string* value);

// Hex digit value, or -1.
int hexDigit(char c);

// Appends the UTF-8 encoding of a codepoint (up to four bytes).
void appendUtf8(std::uint32_t codepoint, std::string* out);

// Parses one quoted string starting at s[i] and advances i past the closing
// quote. Double quotes process backslash escapes (including \uXXXX); single
// quotes are literal strings. Returns false for an unterminated string or a
// malformed escape.
bool parseQuotedAt(std::string_view s, std::size_t& i, std::string* out);

// Parses a whole value as one quoted string; trailing whitespace is allowed.
bool parseQuoted(std::string_view raw, std::string* out);

// Strict scalar parsing: the complete (already trimmed) text must be valid.
bool parseInt(std::string_view raw, long long* out);
bool parseFloat(std::string_view raw, float* out);
bool parseBool(std::string_view raw, bool* out);

// Parses a ["a", 'b'] array. A trailing comma before ']' is accepted.
bool parseStringArray(std::string_view raw, std::vector<std::string>* out);

// Parses "#RRGGBB" or "#RRGGBBAA" (alpha is validated but ignored).
bool parseHexColor(std::string_view text, std::uint32_t* rgb);

// ---------------------------------------------------------------------------
// Multi-line handling
// ---------------------------------------------------------------------------

// Net '[' minus ']' on a line, ignoring quoted strings and comments.
int bracketBalance(std::string_view line);

struct LogicalLine {
    std::string text;
    int number = 0;
};

// Joins physical lines while a `key = [ ... ]` value is still open, so arrays
// may span lines. Comments are dropped only from the lines folded into the
// logical line; number tracks the first physical line for error messages.
std::vector<LogicalLine> logicalLines(std::string_view content);

// ---------------------------------------------------------------------------
// Section headers
// ---------------------------------------------------------------------------

// Parses a header line ("[theme]", "[colors.primary]"). `text` must already be
// trimmed and comment-stripped. Returns false when the line does not start
// with '['; *unterminated is set when it starts with '[' but has no ']'.
// Trailing text after the ']' is ignored here, because callers disagree on
// whether that is malformed (Config reports it, the theme importer does not).
bool parseSectionHeader(std::string_view text, std::string* name,
                        bool* unterminated = nullptr);

}  // namespace pt::toml
