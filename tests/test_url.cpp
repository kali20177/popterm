// URL detection: scheme recognition, punctuation trimming and display-column
// mapping over wide (CJK) cells. No SDL, no window: UrlDetect is pure core.
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "core/Hyperlink.h"
#include "core/Types.h"
#include "core/UrlDetect.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

#define CHECK_EQ_STR(actual, expected)                                    \
    do {                                                                  \
        const std::string a_ = (actual);                                  \
        const std::string e_ = (expected);                                \
        if (a_ != e_) {                                                   \
            std::fprintf(stderr, "%s:%d: expected \"%s\", got \"%s\"\n",   \
                         __FILE__, __LINE__, e_.c_str(), a_.c_str());     \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

// Builds a display row from UTF-8. Wide codepoints claim two cells: a left
// half carrying the codepoint and an isWideRight() filler, exactly like
// VTermEngine::row(). Controls and other zero-width codepoints become a
// normal-width cell so the test can place them at a known column.
std::vector<Cell> rowFrom(std::string_view text) {
    std::vector<Cell> row;
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        uint32_t cp = 0;
        size_t len = 1;
        if (lead < 0x80u) {
            cp = lead;
        } else if ((lead & 0xE0u) == 0xC0u) {
            cp = lead & 0x1Fu;
            len = 2;
        } else if ((lead & 0xF0u) == 0xE0u) {
            cp = lead & 0x0Fu;
            len = 3;
        } else {
            cp = lead & 0x07u;
            len = 4;
        }
        for (size_t k = 1; k < len && i + k < text.size(); ++k) {
            cp = (cp << 6) | (static_cast<unsigned char>(text[i + k]) & 0x3Fu);
        }
        i += len;

        Cell cell;
        cell.cp = cp;
        if (codepointCellWidth(cp) >= 2) {
            cell.flags = 2;
            row.push_back(cell);
            Cell right;
            right.cp = ' ';
            right.flags = kCellWideRight;
            row.push_back(right);
        } else {
            cell.flags = 1;
            row.push_back(cell);
        }
    }
    return row;
}

std::string rowText(const std::vector<Cell>& row, int startCol, int endCol) {
    std::string text;
    for (int x = startCol; x <= endCol && x < static_cast<int>(row.size());
         ++x) {
        const Cell& cell = row[static_cast<size_t>(x)];
        if (cell.isWideRight()) continue;
        const uint32_t cp = cell.cp;
        if (cp < 0x80u) {
            text.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            text.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            text.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            text.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            text.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            text.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return text;
}

const UrlSpan* findUrl(const std::vector<UrlSpan>& urls,
                       std::string_view url) {
    for (const UrlSpan& span : urls) {
        if (span.url == url) return &span;
    }
    return nullptr;
}

void testSchemes() {
    const std::vector<Cell> row = rowFrom(
        "http://example.com https://secure.example ftp://files.example "
        "file:///tmp/x");
    const std::vector<UrlSpan> urls = findUrls(row);
    CHECK(urls.size() == 4u);
    CHECK(urls.size() == 4u && urls[0].url == "http://example.com");
    CHECK(urls.size() == 4u && urls[1].url == "https://secure.example");
    CHECK(urls.size() == 4u && urls[2].url == "ftp://files.example");
    CHECK(urls.size() == 4u && urls[3].url == "file:///tmp/x");

    if (urls.size() == 4u) {
        CHECK(urls[0].startCol == 0);
        CHECK(urls[0].endCol == 17);
        CHECK_EQ_STR(rowText(row, urls[0].startCol, urls[0].endCol),
                     "http://example.com");
        CHECK(urls[1].startCol == 19);
        CHECK_EQ_STR(rowText(row, urls[1].startCol, urls[1].endCol),
                     "https://secure.example");
        CHECK(urls[3].startCol == 62);
        CHECK_EQ_STR(rowText(row, urls[3].startCol, urls[3].endCol),
                     "file:///tmp/x");
    }

    // urlAt returns the span for every column of the first URL.
    const auto atStart = urlAt(row, 0);
    const auto atMiddle = urlAt(row, 8);
    const auto atEnd = urlAt(row, 17);
    CHECK(atStart.has_value());
    CHECK(atMiddle.has_value());
    CHECK(atEnd.has_value());
    CHECK(atStart && atStart->url == "http://example.com");
    CHECK(atMiddle && atMiddle->startCol == 0 &&
          atMiddle->endCol == 17);
    CHECK(atEnd && atEnd->url == "http://example.com");
    CHECK(!urlAt(row, 18).has_value());  // the separating space
}

void testCaseInsensitiveSchemes() {
    const std::vector<Cell> row = rowFrom("HTTPS://Example.COM/Foo");
    const std::vector<UrlSpan> urls = findUrls(row);
    CHECK(urls.size() == 1u);
    CHECK(urls.size() == 1u && urls[0].url == "HTTPS://Example.COM/Foo");
    CHECK(urls.size() == 1u && urls[0].startCol == 0);
    CHECK(urls.size() == 1u &&
          urls[0].endCol == static_cast<int>(row.size()) - 1);

    const std::vector<Cell> mixed = rowFrom("HtTp://x.example FiLe:///y");
    const std::vector<UrlSpan> mixedUrls = findUrls(mixed);
    CHECK(mixedUrls.size() == 2u);
    CHECK(mixedUrls.size() == 2u && mixedUrls[0].url == "HtTp://x.example");
    CHECK(mixedUrls.size() == 2u && mixedUrls[1].url == "FiLe:///y");
}

void testBareWww() {
    const std::vector<Cell> row = rowFrom("www.example.com");
    const std::vector<UrlSpan> urls = findUrls(row);
    CHECK(urls.size() == 1u);
    // Detection keeps the displayed text; the prefix is added at open time.
    CHECK(urls.size() == 1u && urls[0].url == "www.example.com");
    CHECK(urls.size() == 1u && urls[0].startCol == 0);
    CHECK(urls.size() == 1u && urls[0].endCol == 14);

    const std::vector<Cell> upper = rowFrom("WWW.Example.COM");
    const std::vector<UrlSpan> upperUrls = findUrls(upper);
    CHECK(upperUrls.size() == 1u);
    CHECK(upperUrls.size() == 1u &&
          upperUrls[0].url == "WWW.Example.COM");

    CHECK_EQ_STR(linkifiableUrl("www.example.com"),
                 "https://www.example.com");
    CHECK_EQ_STR(linkifiableUrl("WWW.example.com"),
                 "https://WWW.example.com");
    CHECK_EQ_STR(linkifiableUrl("http://example.com"), "http://example.com");
    CHECK_EQ_STR(linkifiableUrl("HtTpS://example.com"),
                 "HtTpS://example.com");
    CHECK_EQ_STR(linkifiableUrl("example.com"), "");
    CHECK_EQ_STR(linkifiableUrl("mailto:user@example.com"), "");
}

void testTrailingPunctuation() {
    const std::vector<Cell> comma =
        rowFrom("see http://example.com, then");
    const std::vector<UrlSpan> commaUrls = findUrls(comma);
    CHECK(commaUrls.size() == 1u);
    CHECK(commaUrls.size() == 1u &&
          commaUrls[0].url == "http://example.com");

    const std::vector<Cell> shouts = rowFrom("http://example.com!!!?");
    const std::vector<UrlSpan> shoutUrls = findUrls(shouts);
    CHECK(shoutUrls.size() == 1u);
    CHECK(shoutUrls.size() == 1u && shoutUrls[0].url == "http://example.com");

    const std::vector<Cell> period = rowFrom("http://example.com.");
    const std::vector<UrlSpan> periodUrls = findUrls(period);
    CHECK(periodUrls.size() == 1u);
    CHECK(periodUrls.size() == 1u && periodUrls[0].url == "http://example.com");

    // A balanced trailing bracket belongs to the path; an unmatched one is
    // surrounding punctuation and is trimmed.
    const std::vector<Cell> balanced =
        rowFrom("https://en.wikipedia.org/wiki/Foo_(bar)");
    const std::vector<UrlSpan> balancedUrls = findUrls(balanced);
    CHECK(balancedUrls.size() == 1u);
    CHECK(balancedUrls.size() == 1u &&
          balancedUrls[0].url ==
              "https://en.wikipedia.org/wiki/Foo_(bar)");

    const std::vector<Cell> parens = rowFrom("(https://example.com)");
    const std::vector<UrlSpan> parenUrls = findUrls(parens);
    CHECK(parenUrls.size() == 1u);
    CHECK(parenUrls.size() == 1u &&
          parenUrls[0].url == "https://example.com");
    CHECK(parenUrls.size() == 1u && parenUrls[0].startCol == 1);
    CHECK(parenUrls.size() == 1u && parenUrls[0].endCol == 19);

    const std::vector<Cell> brackets = rowFrom("[ftp://files.example]");
    const std::vector<UrlSpan> bracketUrls = findUrls(brackets);
    CHECK(bracketUrls.size() == 1u);
    CHECK(bracketUrls.size() == 1u &&
          bracketUrls[0].url == "ftp://files.example");
    CHECK(bracketUrls.size() == 1u && bracketUrls[0].startCol == 1);

    // Angle brackets are not RFC 3986 characters, so they delimit the run
    // without needing a trim rule.
    const std::vector<Cell> angles = rowFrom("<https://example.com>");
    const std::vector<UrlSpan> angleUrls = findUrls(angles);
    CHECK(angleUrls.size() == 1u);
    CHECK(angleUrls.size() == 1u &&
          angleUrls[0].url == "https://example.com");
    CHECK(angleUrls.size() == 1u && angleUrls[0].startCol == 1);
    CHECK(angleUrls.size() == 1u && angleUrls[0].endCol == 19);
}

void testMultipleUrls() {
    const std::vector<Cell> row =
        rowFrom("a https://one.example b www.two.example c");
    const std::vector<UrlSpan> urls = findUrls(row);
    CHECK(urls.size() == 2u);
    const UrlSpan* one = findUrl(urls, "https://one.example");
    const UrlSpan* two = findUrl(urls, "www.two.example");
    CHECK(one != nullptr);
    CHECK(two != nullptr);
    CHECK(one != nullptr && one->startCol == 2);
    CHECK(one != nullptr && one->endCol == 20);
    CHECK(two != nullptr && two->startCol == 24);

    CHECK(urlAt(row, 0) == std::nullopt);
    CHECK(urlAt(row, 5).has_value());
    CHECK(urlAt(row, 22) == std::nullopt);  // the "b"
    CHECK(urlAt(row, 30).has_value());

    // Adjacent wrapped URLs are separate: the depth-zero ')' ends the first,
    // so the second scheme is never swallowed.
    const std::vector<Cell> adjacent =
        rowFrom("(http://a.example)(https://b.example)");
    const std::vector<UrlSpan> adjacentUrls = findUrls(adjacent);
    CHECK(adjacentUrls.size() == 2u);
    CHECK(findUrl(adjacentUrls, "http://a.example") != nullptr);
    CHECK(findUrl(adjacentUrls, "https://b.example") != nullptr);

    // A scheme glued to a host character is not a link.
    const std::vector<Cell> glued = rowFrom("nothttp://x.example");
    CHECK(findUrls(glued).empty());

    // Punctuation before a scheme still starts a link (common inline text).
    const std::vector<Cell> afterColon = rowFrom("see:https://x.example");
    const std::vector<UrlSpan> afterColonUrls = findUrls(afterColon);
    CHECK(afterColonUrls.size() == 1u);
    CHECK(afterColonUrls.size() == 1u && afterColonUrls[0].startCol == 4);
    CHECK(afterColonUrls.size() == 1u &&
          afterColonUrls[0].url == "https://x.example");
}

void testWideColumns() {
    // A wide CJK neighbour shifts every following display column by one.
    const std::vector<Cell> row = rowFrom("你 https://example.com 好");
    CHECK(row.size() == 25u);
    const std::optional<UrlSpan> url = urlAt(row, 3);
    CHECK(url.has_value());
    CHECK(url && url->startCol == 3);
    CHECK(url && url->endCol == 21);
    CHECK(url && url->url == "https://example.com");
    CHECK(!urlAt(row, 0).has_value());   // left half of 你
    CHECK(!urlAt(row, 1).has_value());   // right half of 你
    CHECK(!urlAt(row, 2).has_value());   // space
    CHECK(urlAt(row, 21).has_value());   // URL's last column
    CHECK(!urlAt(row, 22).has_value());  // space after the URL
    CHECK(!urlAt(row, 23).has_value());  // left half of 好
    CHECK(!urlAt(row, 24).has_value());  // right half of 好

    // Heavy text immediately before the URL: the scheme search still finds
    // the link at the column after the wide cell's second half.
    const std::vector<Cell> attached = rowFrom("x你https://a.example");
    const std::vector<UrlSpan> attachedUrls = findUrls(attached);
    CHECK(attachedUrls.size() == 1u);
    CHECK(attachedUrls.size() == 1u && attachedUrls[0].startCol == 3);
    CHECK(attachedUrls.size() == 1u && attachedUrls[0].url ==
                                            "https://a.example");

    // A wide codepoint inside the URL owns two columns; both halves hover.
    const std::vector<Cell> cjkHost = rowFrom("https://例.com");
    const std::vector<UrlSpan> cjkUrls = findUrls(cjkHost);
    CHECK(cjkUrls.size() == 1u);
    CHECK(cjkUrls.size() == 1u && cjkUrls[0].startCol == 0);
    CHECK(cjkUrls.size() == 1u && cjkUrls[0].endCol == 13);
    CHECK(cjkUrls.size() == 1u && cjkUrls[0].url == "https://例.com");
    CHECK(urlAt(cjkHost, 8).has_value());
    CHECK(urlAt(cjkHost, 9).has_value());
}

void testRowEdges() {
    const std::vector<Cell> full = rowFrom("http://a.io");
    const std::vector<UrlSpan> fullUrls = findUrls(full);
    CHECK(fullUrls.size() == 1u);
    CHECK(fullUrls.size() == 1u && fullUrls[0].startCol == 0);
    CHECK(fullUrls.size() == 1u &&
          fullUrls[0].endCol == static_cast<int>(full.size()) - 1);
    CHECK(urlAt(full, static_cast<int>(full.size()) - 1).has_value());

    // The URL ends exactly at the last cell: no trailing separator needed.
    const std::vector<Cell> tail = rowFrom("go http://x.io");
    const std::vector<UrlSpan> tailUrls = findUrls(tail);
    CHECK(tailUrls.size() == 1u);
    CHECK(tailUrls.size() == 1u &&
          tailUrls[0].endCol == static_cast<int>(tail.size()) - 1);

    // It starts at column zero and follows a leading space elsewhere.
    const std::vector<Cell> lead = rowFrom(" http://x.io");
    const std::vector<UrlSpan> leadUrls = findUrls(lead);
    CHECK(leadUrls.size() == 1u);
    CHECK(leadUrls.size() == 1u && leadUrls[0].startCol == 1);
    CHECK(leadUrls.size() == 1u && leadUrls[0].endCol == 11);
}

void testRejections() {
    // Empty and out-of-range columns.
    CHECK(!urlAt(std::span<const Cell>{}, 0).has_value());
    const std::vector<Cell> plain = rowFrom("nothing here");
    CHECK(findUrls(plain).empty());
    CHECK(!urlAt(plain, 0).has_value());
    CHECK(!urlAt(plain, 4).has_value());
    CHECK(!urlAt(plain, -1).has_value());
    CHECK(!urlAt(plain, 9999).has_value());

    // Too short: a scheme/prefix with no body.
    CHECK(findUrls(rowFrom("http://")).empty());
    CHECK(findUrls(rowFrom("www.")).empty());
    CHECK(findUrls(rowFrom("https://.")).empty());

    // A control character ends the run and never appears in the URL.
    const std::vector<Cell> control = rowFrom(std::string("http://x\x01y"));
    const std::vector<UrlSpan> controlUrls = findUrls(control);
    CHECK(controlUrls.size() == 1u);
    CHECK(controlUrls.size() == 1u && controlUrls[0].url == "http://x");
    CHECK(controlUrls.size() == 1u && controlUrls[0].endCol == 7);
    CHECK(!urlAt(control, 9).has_value());  // the codepoint after BEL

    const std::vector<Cell> tab = rowFrom(std::string("http://x\ty"));
    const std::vector<UrlSpan> tabUrls = findUrls(tab);
    CHECK(tabUrls.size() == 1u);
    CHECK(tabUrls.size() == 1u && tabUrls[0].url == "http://x");

    // A control inside the scheme breaks it.
    CHECK(findUrls(rowFrom(std::string("ht\x01tp://x"))).empty());

    // An ideographic space is a separator even though it is non-ASCII.
    const std::vector<Cell> ideographic =
        rowFrom("http://x\xE3\x80\x80y");
    const std::vector<UrlSpan> ideographicUrls = findUrls(ideographic);
    CHECK(ideographicUrls.size() == 1u);
    CHECK(ideographicUrls.size() == 1u &&
          ideographicUrls[0].url == "http://x");

    // Whitespace around a run is not part of the link.
    const std::vector<Cell> spaced = rowFrom("  www.example.com  ");
    const std::vector<UrlSpan> spacedUrls = findUrls(spaced);
    CHECK(spacedUrls.size() == 1u);
    CHECK(spacedUrls.size() == 1u && spacedUrls[0].startCol == 2);
    CHECK(spacedUrls.size() == 1u && spacedUrls[0].endCol == 16);
}

void testOsc8PayloadParsing() {
    // Parameters and URI are split at the first ';'; a missing separator is
    // malformed rather than an empty parameter list with no URI.
    CHECK(!parseOsc8Payload("").has_value());
    CHECK(!parseOsc8Payload("http://example.com").has_value());
    CHECK(!parseOsc8Payload("id=x").has_value());

    const std::optional<Osc8Payload> plain =
        parseOsc8Payload(";http://example.com");
    CHECK(plain.has_value());
    CHECK(plain && plain->id.empty());
    CHECK(plain && plain->uri == "http://example.com");

    // An empty URI closes the current link.
    const std::optional<Osc8Payload> close = parseOsc8Payload(";");
    CHECK(close.has_value());
    CHECK(close && close->uri.empty());

    // Only id= is retained; unknown keys are ignored. Duplicates keep the
    // first occurrence, including an explicitly empty id.
    const std::optional<Osc8Payload> withId =
        parseOsc8Payload("foo=bar:id=42:id=99;https://example.com/a");
    CHECK(withId.has_value());
    CHECK(withId && withId->id == "42");
    CHECK(withId && withId->uri == "https://example.com/a");

    const std::optional<Osc8Payload> emptyId =
        parseOsc8Payload("id=:id=later;http://x");
    CHECK(emptyId.has_value());
    CHECK(emptyId && emptyId->id.empty());

    // Semicolons after the first one belong to the URI.
    const std::optional<Osc8Payload> semicolons =
        parseOsc8Payload("id=1;http://x/a;b;c");
    CHECK(semicolons.has_value());
    CHECK(semicolons && semicolons->uri == "http://x/a;b;c");
}

void testOsc8UriAdmission() {
    // Same whitelist as visible URL detection.
    CHECK(isOpenableHyperlinkUri("http://example.com"));
    CHECK(isOpenableHyperlinkUri("HTTPS://example.com"));
    CHECK(isOpenableHyperlinkUri("ftp://example.com/file"));
    CHECK(isOpenableHyperlinkUri("file:///tmp/x"));
    CHECK(isOpenableHyperlinkUri("www.example.com"));

    // Other schemes, bare hosts and empty values never become links.
    CHECK(!isOpenableHyperlinkUri(""));
    CHECK(!isOpenableHyperlinkUri("javascript:alert(1)"));
    CHECK(!isOpenableHyperlinkUri("mailto:user@example.com"));
    CHECK(!isOpenableHyperlinkUri("data:text/plain,hi"));
    CHECK(!isOpenableHyperlinkUri("example.com"));

    // Control characters and an oversized URI are rejected outright.
    CHECK(!isOpenableHyperlinkUri("http://x/\x01y"));
    CHECK(!isOpenableHyperlinkUri("http://x/ y"));
    std::string huge = "https://";
    huge.append(kMaxHyperlinkUriBytes, 'a');
    CHECK(!isOpenableHyperlinkUri(huge));

    std::string atLimit = "https://";
    atLimit.append(kMaxHyperlinkUriBytes - atLimit.size(), 'a');
    CHECK(atLimit.size() == kMaxHyperlinkUriBytes);
    CHECK(isOpenableHyperlinkUri(atLimit));
}

}  // namespace

int main() {
    testSchemes();
    testCaseInsensitiveSchemes();
    testBareWww();
    testTrailingPunctuation();
    testMultipleUrls();
    testWideColumns();
    testRowEdges();
    testRejections();
    testOsc8PayloadParsing();
    testOsc8UriAdmission();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d url check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("url: all checks passed\n");
    return 0;
}
