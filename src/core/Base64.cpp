#include "core/Base64.h"

#include <cstddef>

namespace pt {
namespace {

constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

}  // namespace

int base64Value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

std::string base64Encode(std::string_view input) {
    std::string out;
    out.reserve(((input.size() + 2) / 3) * 4);
    std::size_t index = 0;
    while (index + 3 <= input.size()) {
        const unsigned int a = static_cast<unsigned char>(input[index]);
        const unsigned int b = static_cast<unsigned char>(input[index + 1]);
        const unsigned int c = static_cast<unsigned char>(input[index + 2]);
        const unsigned int triple = (a << 16) | (b << 8) | c;
        out.push_back(kBase64Alphabet[(triple >> 18) & 0x3F]);
        out.push_back(kBase64Alphabet[(triple >> 12) & 0x3F]);
        out.push_back(kBase64Alphabet[(triple >> 6) & 0x3F]);
        out.push_back(kBase64Alphabet[triple & 0x3F]);
        index += 3;
    }
    const std::size_t remaining = input.size() - index;
    if (remaining == 1) {
        const unsigned int a = static_cast<unsigned char>(input[index]);
        out.push_back(kBase64Alphabet[(a >> 2) & 0x3F]);
        out.push_back(kBase64Alphabet[(a << 4) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (remaining == 2) {
        const unsigned int a = static_cast<unsigned char>(input[index]);
        const unsigned int b = static_cast<unsigned char>(input[index + 1]);
        out.push_back(kBase64Alphabet[(a >> 2) & 0x3F]);
        out.push_back(kBase64Alphabet[((a << 4) | (b >> 4)) & 0x3F]);
        out.push_back(kBase64Alphabet[(b << 2) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

Result<std::string> base64Decode(std::string_view input) {
    if (input.size() % 4 != 0) return fail("invalid base64 length");
    std::string out;
    out.reserve(input.size() / 4 * 3);
    for (std::size_t i = 0; i < input.size(); i += 4) {
        const char c0 = input[i];
        const char c1 = input[i + 1];
        const char c2 = input[i + 2];
        const char c3 = input[i + 3];
        const int v0 = base64Value(static_cast<unsigned char>(c0));
        const int v1 = base64Value(static_cast<unsigned char>(c1));
        if (v0 < 0 || v1 < 0) return fail("invalid base64 digit");
        const bool pad2 = c2 == '=';
        const bool pad3 = c3 == '=';
        if (pad2 && !pad3) return fail("invalid base64 padding");
        if ((pad2 || pad3) && i + 4 != input.size()) {
            return fail("base64 padding before end");
        }
        const int v2 =
            pad2 ? 0 : base64Value(static_cast<unsigned char>(c2));
        const int v3 =
            pad3 ? 0 : base64Value(static_cast<unsigned char>(c3));
        if (v2 < 0 || v3 < 0) return fail("invalid base64 digit");
        const unsigned int triple =
            (static_cast<unsigned int>(v0) << 18) |
            (static_cast<unsigned int>(v1) << 12) |
            (static_cast<unsigned int>(v2) << 6) |
            static_cast<unsigned int>(v3);
        out.push_back(static_cast<char>((triple >> 16) & 0xFF));
        if (!pad2) out.push_back(static_cast<char>((triple >> 8) & 0xFF));
        if (!pad3) out.push_back(static_cast<char>(triple & 0xFF));
    }
    return out;
}

}  // namespace pt
