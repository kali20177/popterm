#include "core/Toml.h"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <sstream>
#include <utility>

namespace pt::toml {
namespace {

void appendEscape(char escaped, std::string* out) {
    switch (escaped) {
        case 'n': out->push_back('\n'); break;
        case 't': out->push_back('\t'); break;
        case 'r': out->push_back('\r'); break;
        case 'b': out->push_back('\b'); break;
        case 'f': out->push_back('\f'); break;
        case '"': out->push_back('"'); break;
        case '\\': out->push_back('\\'); break;
        default: out->push_back(escaped); break;  // lenient, like the old code
    }
}

}  // namespace

std::string trim(std::string_view in) {
    size_t begin = 0;
    size_t end = in.size();
    while (begin < end &&
           std::isspace(static_cast<unsigned char>(in[begin]))) {
        ++begin;
    }
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(in[end - 1]))) {
        --end;
    }
    return std::string(in.substr(begin, end - begin));
}

std::string stripComment(std::string_view line) {
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (c == '\'') inSingle = false;
        } else if (c == '"') {
            inDouble = true;
        } else if (c == '\'') {
            inSingle = true;
        } else if (c == '#') {
            return std::string(line.substr(0, i));
        }
    }
    return std::string(line);
}

std::size_t commentIndex(std::string_view line) {
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (c == '\'') inSingle = false;
        } else if (c == '"') {
            inDouble = true;
        } else if (c == '\'') {
            inSingle = true;
        } else if (c == '#') {
            return i;
        }
    }
    return std::string::npos;
}

std::size_t findEquals(std::string_view line) {
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (c == '\'') inSingle = false;
        } else if (c == '"') {
            inDouble = true;
        } else if (c == '\'') {
            inSingle = true;
        } else if (c == '=') {
            return i;
        }
    }
    return std::string::npos;
}

bool splitKeyValue(std::string_view text, std::string* key,
                   std::string* value) {
    const size_t equals = findEquals(text);
    if (equals == std::string::npos) return false;
    if (key) *key = trim(text.substr(0, equals));
    if (value) *value = trim(text.substr(equals + 1));
    return true;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void appendUtf8(std::uint32_t codepoint, std::string* out) {
    if (codepoint <= 0x7F) {
        out->push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FF) {
        out->push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        out->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else if (codepoint <= 0xFFFF) {
        out->push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        out->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        out->push_back(static_cast<char>(0xF0 | (codepoint >> 18)));
        out->push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        out->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
}

bool parseQuotedAt(std::string_view s, std::size_t& i, std::string* out) {
    if (i >= s.size()) return false;
    const char quote = s[i];
    if (quote != '"' && quote != '\'') return false;
    ++i;
    std::string result;
    while (i < s.size()) {
        const char c = s[i++];
        if (quote == '"' && c == '\\') {
            if (i >= s.size()) return false;
            if (s[i] == 'u') {
                if (i + 4 >= s.size()) return false;
                std::uint32_t codepoint = 0;
                for (int digit = 0; digit < 4; ++digit) {
                    const size_t index = i + 1 + static_cast<size_t>(digit);
                    const int value = hexDigit(s[index]);
                    if (value < 0) return false;
                    codepoint = (codepoint << 4) |
                                static_cast<std::uint32_t>(value);
                }
                i += 5;
                appendUtf8(codepoint, &result);
            } else {
                appendEscape(s[i++], &result);
            }
        } else if (c == quote) {
            *out = std::move(result);
            return true;
        } else {
            result.push_back(c);
        }
    }
    return false;
}

bool parseQuoted(std::string_view raw, std::string* out) {
    // Callers pass an already trimmed value most of the time; trimming here
    // too keeps the theme importer (which used to trim) and Config
    // (which used to require a pre-trimmed value) on the same path.
    const std::string text = trim(raw);
    size_t i = 0;
    std::string value;
    if (!parseQuotedAt(text, i, &value)) return false;
    while (i < text.size() &&
           std::isspace(static_cast<unsigned char>(text[i]))) {
        ++i;
    }
    if (i != text.size()) return false;
    *out = std::move(value);
    return true;
}

bool parseInt(std::string_view raw, long long* out) {
    if (raw.empty()) return false;
    const std::string text(raw);
    errno = 0;
    char* end = nullptr;
    const long long v = std::strtoll(text.c_str(), &end, 10);
    if (errno != 0 || end == text.c_str() || *end != '\0') return false;
    *out = v;
    return true;
}

bool parseFloat(std::string_view raw, float* out) {
    if (raw.empty()) return false;
    const std::string text(raw);
    errno = 0;
    char* end = nullptr;
    const float v = std::strtof(text.c_str(), &end);
    if (end == text.c_str() || *end != '\0' || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

bool parseBool(std::string_view raw, bool* out) {
    if (raw == "true") {
        *out = true;
        return true;
    }
    if (raw == "false") {
        *out = false;
        return true;
    }
    return false;
}

bool parseStringArray(std::string_view raw, std::vector<std::string>* out) {
    if (raw.size() < 2 || raw.front() != '[') return false;
    size_t i = 1;
    auto skipWs = [&]() {
        while (i < raw.size() &&
               std::isspace(static_cast<unsigned char>(raw[i]))) {
            ++i;
        }
    };
    auto atEnd = [&]() {
        skipWs();
        return i == raw.size();
    };

    skipWs();
    if (i < raw.size() && raw[i] == ']') return atEnd();

    while (i < raw.size()) {
        std::string item;
        if (!parseQuotedAt(raw, i, &item)) return false;
        out->push_back(std::move(item));
        skipWs();
        if (i >= raw.size()) return false;
        if (raw[i] == ']') {
            ++i;
            return atEnd();
        }
        if (raw[i] != ',') return false;
        ++i;
        skipWs();
        if (i < raw.size() && raw[i] == ']') {  // trailing comma
            ++i;
            return atEnd();
        }
    }
    return false;
}

bool parseHexColor(std::string_view text, std::uint32_t* rgb) {
    if ((text.size() != 7 && text.size() != 9) || text.front() != '#') {
        return false;
    }
    int v[6];
    for (int i = 0; i < 6; ++i) {
        v[i] = hexDigit(text[static_cast<size_t>(i) + 1]);
        if (v[i] < 0) return false;
    }
    if (text.size() == 9 &&
        (hexDigit(text[7]) < 0 || hexDigit(text[8]) < 0)) {
        return false;
    }
    *rgb = (static_cast<std::uint32_t>(v[0] * 16 + v[1]) << 16) |
           (static_cast<std::uint32_t>(v[2] * 16 + v[3]) << 8) |
           static_cast<std::uint32_t>(v[4] * 16 + v[5]);
    return true;
}

int bracketBalance(std::string_view line) {
    int depth = 0;
    bool inDouble = false;
    bool inSingle = false;
    bool escaped = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                inDouble = false;
            }
        } else if (inSingle) {
            if (c == '\'') inSingle = false;
        } else if (c == '#') {
            break;
        } else if (c == '"') {
            inDouble = true;
        } else if (c == '\'') {
            inSingle = true;
        } else if (c == '[') {
            ++depth;
        } else if (c == ']') {
            --depth;
        }
    }
    return depth;
}

std::vector<LogicalLine> logicalLines(std::string_view content) {
    std::vector<LogicalLine> out;
    std::istringstream in{std::string(content)};
    std::string line;
    int lineNo = 0;
    bool collecting = false;
    int pendingNo = 0;
    int depth = 0;
    std::string pending;

    while (std::getline(in, line)) {
        ++lineNo;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const std::string noComment = stripComment(line);

        if (collecting) {
            const std::string part = trim(noComment);
            if (!part.empty()) {
                if (!pending.empty()) pending.push_back(' ');
                pending += part;
            }
            depth += bracketBalance(noComment);
            if (depth <= 0) {
                out.push_back({pending, pendingNo});
                collecting = false;
                pending.clear();
            }
            continue;
        }

        const size_t equals = findEquals(noComment);
        if (equals != std::string::npos) {
            const std::string value =
                trim(std::string_view(noComment).substr(equals + 1));
            if (!value.empty() && value.front() == '[') {
                const int delta = bracketBalance(noComment);
                if (delta > 0) {
                    collecting = true;
                    pending = trim(noComment);
                    pendingNo = lineNo;
                    depth = delta;
                    continue;
                }
            }
        }
        out.push_back({line, lineNo});
    }
    if (collecting) out.push_back({pending, pendingNo});
    return out;
}

bool parseSectionHeader(std::string_view text, std::string* name,
                        bool* unterminated) {
    if (unterminated) *unterminated = false;
    if (text.empty() || text.front() != '[') return false;
    const size_t close = text.find(']');
    if (close == std::string::npos) {
        if (unterminated) *unterminated = true;
        return false;
    }
    if (name) *name = trim(text.substr(1, close - 1));
    return true;
}

}  // namespace pt::toml
