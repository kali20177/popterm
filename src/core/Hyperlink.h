// OSC 8 hyperlink payload parsing and admission rules.
//
// Pure core code: no SDL and no engine. The terminal engine splits the raw
// byte stream at OSC 8 sequences, accumulates a complete payload across feed
// calls and hands the part between "OSC 8;" and the BEL/ST terminator to
// parseOsc8Payload(). The same function pair is unit-tested without a window.
#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace pt {

// One hyperlink interval covers at most one URI; a later link never steals
// cells from an earlier one. The bounds match the spec: a hostile stream may
// not grow the link table or a single URI without limit.
inline constexpr std::size_t kMaxHyperlinks = 4096;
inline constexpr std::size_t kMaxHyperlinkUriBytes = 2048;

// Largest complete OSC 8 payload (parameters + ';' + URI) the engine buffers
// while waiting for the terminator. Anything longer is discarded, so a
// missing BEL/ST cannot allocate without bound.
inline constexpr std::size_t kMaxOsc8PayloadBytes = 4096;

// One parsed OSC 8 open. `uri` empty means "end the current link"; `id` is
// parsed but not exposed, because this batch identifies a link by its URI.
struct Osc8Payload {
    std::string id;
    std::string uri;

    friend bool operator==(const Osc8Payload&, const Osc8Payload&) = default;
};

// The part of a hyperlink that lies on one display row. Columns are inclusive
// display cell columns; a wide (CJK) cell covers both of its halves. App maps
// this onto the hover underline and the click target; the renderer never sees
// it.
struct HyperlinkSpan {
    int startCol = 0;
    int endCol = 0;
    std::string uri;

    friend bool operator==(const HyperlinkSpan&, const HyperlinkSpan&) = default;
};

// Splits a complete OSC 8 payload -- everything after "OSC 8;" and before the
// BEL/ST terminator -- into its parameter list and URI. Parameters are
// `key=value` pairs separated by ':' and only `id=` is retained (the first
// occurrence wins); unknown keys are ignored. A payload without the ';'
// between parameters and URI is malformed and yields nullopt. An empty URI is
// valid and closes the current link.
//
// The caller bounds the payload length before calling this. The parser still
// copies at most that payload, so a test can pass any input without a second
// limit here.
std::optional<Osc8Payload> parseOsc8Payload(std::string_view payload);

// True when `uri` may become a link. This is the same whitelist as visible
// URL detection: http, https, ftp and file (and a bare `www.` address, which
// gets the https:// prefix at open time). Empty URIs, oversized URIs, control
// characters and every other scheme are rejected, so they behave as ordinary
// text.
bool isOpenableHyperlinkUri(std::string_view uri);

}  // namespace pt
