// OSC 8 payload parsing and URI admission; see core/Hyperlink.h.
#include "core/Hyperlink.h"

#include "core/UrlDetect.h"

namespace pt {

std::optional<Osc8Payload> parseOsc8Payload(std::string_view payload) {
    // The first ';' separates the parameter list from the URI. Later
    // semicolons are part of the URI, which RFC 3986 allows.
    const size_t sep = payload.find(';');
    if (sep == std::string_view::npos) return std::nullopt;

    Osc8Payload out;
    out.uri.assign(payload.substr(sep + 1));

    const std::string_view params = payload.substr(0, sep);
    size_t pos = 0;
    bool idSeen = false;
    while (pos <= params.size()) {
        const size_t end = params.find(':', pos);
        const std::string_view token =
            params.substr(pos, end == std::string_view::npos
                                   ? std::string_view::npos
                                   : end - pos);
        constexpr std::string_view kIdPrefix = "id=";
        if (!idSeen && token.starts_with(kIdPrefix)) {
            out.id.assign(token.substr(kIdPrefix.size()));
            idSeen = true;
        }
        if (end == std::string_view::npos) break;
        pos = end + 1;
    }
    return out;
}

bool isOpenableHyperlinkUri(std::string_view uri) {
    if (uri.empty() || uri.size() > kMaxHyperlinkUriBytes) return false;
    // OSC strings can carry raw control bytes; SDL_OpenURL must never see
    // them. URL detection already stops at whitespace, so the whitelist path
    // never produces one either.
    for (const char ch : uri) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte <= 0x20 || byte == 0x7f) return false;
    }
    return !linkifiableUrl(uri).empty();
}

}  // namespace pt
