#include "app/UpdateManifest.h"

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/HttpUrl.h"
#include "core/Semver.h"

namespace pt {
namespace {

constexpr int kMaxJsonDepth = 32;
constexpr int kSupportedManifestSchema = 1;

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    std::string text;  // string value or raw number token
    std::vector<JsonValue> array;
    std::vector<std::pair<std::string, JsonValue>> object;

    const JsonValue* member(std::string_view key) const {
        if (type != Type::Object) return nullptr;
        for (const auto& [name, value] : object) {
            if (name == key) return &value;
        }
        return nullptr;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view input) : input_(input) {}

    bool parse(JsonValue* out) {
        skipWhitespace();
        if (!parseValue(out, 0)) return false;
        skipWhitespace();
        if (pos_ != input_.size()) {
            error_ = "trailing data after JSON value";
            return false;
        }
        return true;
    }

    const std::string& error() const { return error_; }

private:
    void skipWhitespace() {
        while (pos_ < input_.size()) {
            const char c = input_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool fail(const std::string& message) {
        if (error_.empty()) error_ = message;
        return false;
    }

    bool parseValue(JsonValue* out, int depth) {
        if (depth > kMaxJsonDepth) return fail("JSON nesting too deep");
        skipWhitespace();
        if (pos_ >= input_.size()) return fail("unexpected end of JSON");
        const char c = input_[pos_];
        if (c == '{') return parseObject(out, depth);
        if (c == '[') return parseArray(out, depth);
        if (c == '"') {
            out->type = JsonValue::Type::String;
            return parseString(&out->text);
        }
        if (c == 't' && input_.substr(pos_, 4) == "true") {
            pos_ += 4;
            out->type = JsonValue::Type::Bool;
            out->boolean = true;
            return true;
        }
        if (c == 'f' && input_.substr(pos_, 5) == "false") {
            pos_ += 5;
            out->type = JsonValue::Type::Bool;
            out->boolean = false;
            return true;
        }
        if (c == 'n' && input_.substr(pos_, 4) == "null") {
            pos_ += 4;
            out->type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out);
        return fail("unexpected character in JSON");
    }

    bool parseObject(JsonValue* out, int depth) {
        ++pos_;  // '{'
        out->type = JsonValue::Type::Object;
        skipWhitespace();
        if (pos_ < input_.size() && input_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skipWhitespace();
            if (pos_ >= input_.size() || input_[pos_] != '"') {
                return fail("expected object key");
            }
            std::string key;
            if (!parseString(&key)) return false;
            for (const auto& [existing, ignored] : out->object) {
                (void)ignored;
                if (existing == key) return fail("duplicate object key: " + key);
            }
            skipWhitespace();
            if (pos_ >= input_.size() || input_[pos_] != ':') {
                return fail("expected ':' after object key");
            }
            ++pos_;
            JsonValue value;
            if (!parseValue(&value, depth + 1)) return false;
            out->object.emplace_back(std::move(key), std::move(value));
            skipWhitespace();
            if (pos_ >= input_.size()) return fail("unterminated object");
            if (input_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (input_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return fail("expected ',' or '}' in object");
        }
    }

    bool parseArray(JsonValue* out, int depth) {
        ++pos_;  // '['
        out->type = JsonValue::Type::Array;
        skipWhitespace();
        if (pos_ < input_.size() && input_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            JsonValue value;
            if (!parseValue(&value, depth + 1)) return false;
            out->array.push_back(std::move(value));
            skipWhitespace();
            if (pos_ >= input_.size()) return fail("unterminated array");
            if (input_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (input_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return fail("expected ',' or ']' in array");
        }
    }

    static void appendUtf8(std::string* out, std::uint32_t codepoint) {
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
            out->push_back(
                static_cast<char>(0x80 | ((codepoint >> 12) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
            out->push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
        }
    }

    bool parseHex4(std::uint32_t* value) {
        if (pos_ + 4 > input_.size()) return fail("truncated unicode escape");
        std::uint32_t result = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = input_[pos_++];
            result <<= 4;
            if (c >= '0' && c <= '9') {
                result |= static_cast<std::uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                result |= static_cast<std::uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                result |= static_cast<std::uint32_t>(c - 'A' + 10);
            } else {
                return fail("invalid unicode escape");
            }
        }
        *value = result;
        return true;
    }

    bool parseString(std::string* out) {
        if (pos_ >= input_.size() || input_[pos_] != '"') {
            return fail("expected string");
        }
        ++pos_;
        out->clear();
        while (pos_ < input_.size()) {
            const unsigned char c = static_cast<unsigned char>(input_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return fail("control character in string");
            if (c != '\\') {
                out->push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= input_.size()) return fail("truncated escape");
            const char escape = input_[pos_++];
            switch (escape) {
                case '"': out->push_back('"'); break;
                case '\\': out->push_back('\\'); break;
                case '/': out->push_back('/'); break;
                case 'b': out->push_back('\b'); break;
                case 'f': out->push_back('\f'); break;
                case 'n': out->push_back('\n'); break;
                case 'r': out->push_back('\r'); break;
                case 't': out->push_back('\t'); break;
                case 'u': {
                    std::uint32_t first = 0;
                    if (!parseHex4(&first)) return false;
                    std::uint32_t codepoint = first;
                    if (first >= 0xD800 && first <= 0xDBFF) {
                        if (pos_ + 2 > input_.size() ||
                            input_[pos_] != '\\' || input_[pos_ + 1] != 'u') {
                            return fail("missing low surrogate");
                        }
                        pos_ += 2;
                        std::uint32_t second = 0;
                        if (!parseHex4(&second)) return false;
                        if (second < 0xDC00 || second > 0xDFFF) {
                            return fail("invalid low surrogate");
                        }
                        codepoint = 0x10000 + ((first - 0xD800) << 10) +
                                    (second - 0xDC00);
                    } else if (first >= 0xDC00 && first <= 0xDFFF) {
                        return fail("unexpected low surrogate");
                    }
                    appendUtf8(out, codepoint);
                    break;
                }
                default: return fail("invalid escape sequence");
            }
        }
        return fail("unterminated string");
    }

    bool parseNumber(JsonValue* out) {
        const std::size_t start = pos_;
        if (input_[pos_] == '-') ++pos_;
        if (pos_ >= input_.size()) return fail("invalid number");
        if (input_[pos_] == '0') {
            ++pos_;
        } else if (input_[pos_] >= '1' && input_[pos_] <= '9') {
            while (pos_ < input_.size() && input_[pos_] >= '0' &&
                   input_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return fail("invalid number");
        }
        if (pos_ < input_.size() && input_[pos_] == '.') {
            ++pos_;
            if (pos_ >= input_.size() || input_[pos_] < '0' ||
                input_[pos_] > '9') {
                return fail("invalid number fraction");
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' &&
                   input_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (pos_ < input_.size() &&
            (input_[pos_] == 'e' || input_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < input_.size() &&
                (input_[pos_] == '+' || input_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= input_.size() || input_[pos_] < '0' ||
                input_[pos_] > '9') {
                return fail("invalid number exponent");
            }
            while (pos_ < input_.size() && input_[pos_] >= '0' &&
                   input_[pos_] <= '9') {
                ++pos_;
            }
        }
        out->type = JsonValue::Type::Number;
        out->text = std::string(input_.substr(start, pos_ - start));
        return true;
    }

    std::string_view input_;
    std::size_t pos_ = 0;
    std::string error_;
};

bool parseIntegerToken(std::string_view token, long long* out) {
    if (token.empty()) return false;
    std::size_t index = 0;
    bool negative = false;
    if (token[0] == '-') {
        negative = true;
        index = 1;
        if (index >= token.size()) return false;
    }
    unsigned long long value = 0;
    const unsigned long long limit =
        negative
            ? static_cast<unsigned long long>(
                  std::numeric_limits<long long>::max()) +
                  1ULL
            : static_cast<unsigned long long>(
                  std::numeric_limits<long long>::max());
    for (; index < token.size(); ++index) {
        const char c = token[index];
        if (c < '0' || c > '9') return false;
        const unsigned long long digit =
            static_cast<unsigned long long>(c - '0');
        if (value > (limit - digit) / 10ULL) return false;
        value = value * 10ULL + digit;
    }
    if (negative) {
        if (value == static_cast<unsigned long long>(
                         std::numeric_limits<long long>::max()) +
                         1ULL) {
            *out = std::numeric_limits<long long>::min();
        } else {
            *out = -static_cast<long long>(value);
        }
    } else {
        *out = static_cast<long long>(value);
    }
    return true;
}

bool requireString(const JsonValue& object, std::string_view key,
                   bool allowEmpty, std::string* out, std::string* error) {
    const JsonValue* value = object.member(key);
    if (!value) {
        *error = "manifest missing " + std::string(key);
        return false;
    }
    if (value->type != JsonValue::Type::String) {
        *error = "manifest " + std::string(key) + " must be a string";
        return false;
    }
    if (!allowEmpty && value->text.empty()) {
        *error = "manifest " + std::string(key) + " must not be empty";
        return false;
    }
    *out = value->text;
    return true;
}

bool optionalString(const JsonValue& object, std::string_view key,
                    std::string* out, std::string* error) {
    const JsonValue* value = object.member(key);
    if (!value) {
        out->clear();
        return true;
    }
    if (value->type != JsonValue::Type::String) {
        *error = "manifest " + std::string(key) + " must be a string";
        return false;
    }
    *out = value->text;
    return true;
}

bool requireInteger(const JsonValue& object, std::string_view key,
                    long long* out, std::string* error) {
    const JsonValue* value = object.member(key);
    if (!value) {
        *error = "manifest missing " + std::string(key);
        return false;
    }
    if (value->type != JsonValue::Type::Number ||
        !parseIntegerToken(value->text, out)) {
        *error = "manifest " + std::string(key) + " must be an integer";
        return false;
    }
    return true;
}

bool isLowerHex64(std::string_view text) {
    if (text.size() != 64) return false;
    for (const char c : text) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool validAssetName(std::string_view name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (const char c : name) {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (c == '/' || c == '\\' || byte < 0x20 || byte == 0x7F) return false;
    }
    return true;
}

bool parseAsset(const JsonValue& value, UpdateAsset* out, std::string* error) {
    if (value.type != JsonValue::Type::Object) {
        *error = "manifest assets entries must be objects";
        return false;
    }
    if (!requireString(value, "platform", false, &out->platform, error) ||
        !requireString(value, "arch", false, &out->arch, error) ||
        !optionalString(value, "distro", &out->distro, error) ||
        !optionalString(value, "release", &out->release, error) ||
        !requireString(value, "name", false, &out->name, error) ||
        !requireString(value, "url", false, &out->url, error) ||
        !requireString(value, "sha256", false, &out->sha256, error)) {
        return false;
    }
    if (!requireInteger(value, "size", &out->size, error)) return false;
    if (!isHttpsUrl(out->url)) {
        *error = "manifest asset url must use https://";
        return false;
    }
    if (!validAssetName(out->name)) {
        *error = "manifest asset name is invalid";
        return false;
    }
    if (!isLowerHex64(out->sha256)) {
        *error = "manifest asset sha256 must be 64 lowercase hex digits";
        return false;
    }
    if (out->size < 0) {
        *error = "manifest asset size must not be negative";
        return false;
    }
    return true;
}

}  // namespace

Result<UpdateManifest> parseUpdateManifest(std::string_view json) {
    JsonValue root;
    JsonParser parser(json);
    if (!parser.parse(&root)) {
        return fail("invalid manifest JSON: " + parser.error());
    }
    if (root.type != JsonValue::Type::Object) {
        return fail("manifest root must be an object");
    }

    std::string error;
    long long schema = 0;
    if (!requireInteger(root, "schema", &schema, &error)) return fail(error);
    if (schema != kSupportedManifestSchema) {
        return fail("unsupported manifest schema: " + std::to_string(schema));
    }

    UpdateManifest manifest;
    manifest.schema = static_cast<int>(schema);
    if (!requireString(root, "version", false, &manifest.version, &error)) {
        return fail(error);
    }
    if (!isValidNumericVersion(manifest.version)) {
        return fail("manifest version is not numeric: " + manifest.version);
    }
    if (!requireString(root, "tag", false, &manifest.tag, &error)) {
        return fail(error);
    }
    if (!requireString(root, "page", false, &manifest.page, &error)) {
        return fail(error);
    }
    if (!isHttpsUrl(manifest.page)) {
        return fail("manifest page must use https://");
    }
    if (!optionalString(root, "published_at", &manifest.publishedAt, &error) ||
        !optionalString(root, "notes", &manifest.notes, &error)) {
        return fail(error);
    }

    const JsonValue* assets = root.member("assets");
    if (!assets) return fail("manifest missing assets");
    if (assets->type != JsonValue::Type::Array) {
        return fail("manifest assets must be an array");
    }
    if (assets->array.empty()) return fail("manifest has no assets");
    for (const JsonValue& entry : assets->array) {
        UpdateAsset asset;
        if (!parseAsset(entry, &asset, &error)) return fail(error);
        manifest.assets.push_back(std::move(asset));
    }
    return manifest;
}

const UpdateAsset* findUpdateAsset(const UpdateManifest& manifest,
                                   std::string_view platform,
                                   std::string_view arch,
                                   std::string_view distro,
                                   std::string_view release) {
    for (const UpdateAsset& asset : manifest.assets) {
        if (asset.platform == platform && asset.arch == arch &&
            asset.distro == distro && asset.release == release) {
            return &asset;
        }
    }
    return nullptr;
}

}  // namespace pt
