#include "core/HttpUrl.h"

#include <algorithm>
#include <cctype>
#include <cstddef>

namespace pt {

bool isHttpsUrl(std::string_view url) {
    constexpr std::string_view kScheme = "https://";
    if (url.size() <= kScheme.size() || url.size() > 2048) return false;
    for (std::size_t i = 0; i < kScheme.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(url[i]);
        if (std::tolower(c) != static_cast<unsigned char>(kScheme[i])) {
            return false;
        }
    }
    const std::string_view rest = url.substr(kScheme.size());
    for (const char c : rest) {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (byte <= 0x20 || byte == 0x7F) return false;
    }
    const std::size_t authorityEnd = rest.find_first_of("/?#");
    const std::string_view authority =
        authorityEnd == std::string_view::npos ? rest
                                               : rest.substr(0, authorityEnd);
    if (authority.empty()) return false;
    if (authority.find('@') != std::string_view::npos) return false;
    if (authority.find('\\') != std::string_view::npos) return false;
    // A host must start with a label character or an IPv6 bracket.
    const char first = authority.front();
    if (first == ':' || (first == '[' && authority.size() < 3)) return false;
    return true;
}

}  // namespace pt
