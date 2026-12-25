#include "app/UpdateManifest.h"

#include <cstdint>
#include <limits>
#include <optional>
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

template <class T, class U>
Result<T> forwardError(const Result<U>& result) {
    return fail(result.error().message, result.error().code);
}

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

    Result<JsonValue> parse() {
        skipWhitespace();
        auto value = parseValue(0);
        if (!value) return value;
        skipWhitespace();
        if (pos_ != input_.size()) {
            return fail("trailing data after JSON value");
        }
        return value;
    }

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

    Result<JsonValue> parseValue(int depth) {
        if (depth > kMaxJsonDepth) return fail("JSON nesting too deep");
        skipWhitespace();
        if (pos_ >= input_.size()) return fail("unexpected end of JSON");
        const char c = input_[pos_];
        if (c == '{') return parseObject(depth);
        if (c == '[') return parseArray(depth);
        if (c == '"') {
            auto text = parseString();
            if (!text) return forwardError<JsonValue>(text);
            JsonValue value;
            value.type = JsonValue::Type::String;
            value.text = std::move(*text);
            return value;
        }
        if (c == 't' && input_.substr(pos_, 4) == "true") {
            pos_ += 4;
            JsonValue value;
            value.type = JsonValue::Type::Bool;
            value.boolean = true;
            return value;
        }
        if (c == 'f' && input_.substr(pos_, 5) == "false") {
            pos_ += 5;
            JsonValue value;
            value.type = JsonValue::Type::Bool;
            value.boolean = false;
            return value;
        }
        if (c == 'n' && input_.substr(pos_, 4) == "null") {
            pos_ += 4;
            return JsonValue{};
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber();
        return fail("unexpected character in JSON");
    }

    Result<JsonValue> parseObject(int depth) {
        ++pos_;  // '{'
        JsonValue out;
        out.type = JsonValue::Type::Object;
        skipWhitespace();
        if (pos_ < input_.size() && input_[pos_] == '}') {
            ++pos_;
            return out;
        }
        for (;;) {
            skipWhitespace();
            if (pos_ >= input_.size() || input_[pos_] != '"') {
                return fail("expected object key");
            }
            auto key = parseString();
            if (!key) return forwardError<JsonValue>(key);
            for (const auto& [existing, ignored] : out.object) {
                (void)ignored;
                if (existing == *key) {
                    return fail("duplicate object key: " + *key);
                }
            }
            skipWhitespace();
            if (pos_ >= input_.size() || input_[pos_] != ':') {
                return fail("expected ':' after object key");
            }
            ++pos_;
            auto value = parseValue(depth + 1);
            if (!value) return value;
            out.object.emplace_back(std::move(*key), std::move(*value));
            skipWhitespace();
            if (pos_ >= input_.size()) return fail("unterminated object");
            if (input_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (input_[pos_] == '}') {
                ++pos_;
                return out;
            }
            return fail("expected ',' or '}' in object");
        }
    }

    Result<JsonValue> parseArray(int depth) {
        ++pos_;  // '['
        JsonValue out;
        out.type = JsonValue::Type::Array;
        skipWhitespace();
        if (pos_ < input_.size() && input_[pos_] == ']') {
            ++pos_;
            return out;
        }
        for (;;) {
            auto value = parseValue(depth + 1);
            if (!value) return value;
            out.array.push_back(std::move(*value));
            skipWhitespace();
            if (pos_ >= input_.size()) return fail("unterminated array");
            if (input_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (input_[pos_] == ']') {
                ++pos_;
                return out;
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

    Result<std::uint32_t> parseHex4() {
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
        return result;
    }

    Result<std::string> parseString() {
        if (pos_ >= input_.size() || input_[pos_] != '"') {
            return fail("expected string");
        }
        ++pos_;
        std::string out;
        while (pos_ < input_.size()) {
            const unsigned char c = static_cast<unsigned char>(input_[pos_++]);
            if (c == '"') return out;
            if (c < 0x20) return fail("control character in string");
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= input_.size()) return fail("truncated escape");
            const char escape = input_[pos_++];
            switch (escape) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    auto first = parseHex4();
                    if (!first) return forwardError<std::string>(first);
                    std::uint32_t codepoint = *first;
                    if (*first >= 0xD800 && *first <= 0xDBFF) {
                        if (pos_ + 2 > input_.size() ||
                            input_[pos_] != '\\' || input_[pos_ + 1] != 'u') {
                            return fail("missing low surrogate");
                        }
                        pos_ += 2;
                        auto second = parseHex4();
                        if (!second) return forwardError<std::string>(second);
                        if (*second < 0xDC00 || *second > 0xDFFF) {
                            return fail("invalid low surrogate");
                        }
                        codepoint = 0x10000 + ((*first - 0xD800) << 10) +
                                    (*second - 0xDC00);
                    } else if (*first >= 0xDC00 && *first <= 0xDFFF) {
                        return fail("unexpected low surrogate");
                    }
                    appendUtf8(&out, codepoint);
                    break;
                }
                default: return fail("invalid escape sequence");
            }
        }
        return fail("unterminated string");
    }

    Result<JsonValue> parseNumber() {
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
        JsonValue value;
        value.type = JsonValue::Type::Number;
        value.text = std::string(input_.substr(start, pos_ - start));
        return value;
    }

    std::string_view input_;
    std::size_t pos_ = 0;
};

std::optional<long long> parseIntegerToken(std::string_view token) {
    if (token.empty()) return std::nullopt;
    std::size_t index = 0;
    bool negative = false;
    if (token[0] == '-') {
        negative = true;
        index = 1;
        if (index >= token.size()) return std::nullopt;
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
        if (c < '0' || c > '9') return std::nullopt;
        const unsigned long long digit =
            static_cast<unsigned long long>(c - '0');
        if (value > (limit - digit) / 10ULL) return std::nullopt;
        value = value * 10ULL + digit;
    }
    if (negative) {
        if (value == static_cast<unsigned long long>(
                         std::numeric_limits<long long>::max()) +
                         1ULL) {
            return std::numeric_limits<long long>::min();
        }
        return -static_cast<long long>(value);
    }
    return static_cast<long long>(value);
}

Result<std::string> requireString(const JsonValue& object,
                                  std::string_view key, bool allowEmpty) {
    const JsonValue* value = object.member(key);
    if (!value) return fail("manifest missing " + std::string(key));
    if (value->type != JsonValue::Type::String) {
        return fail("manifest " + std::string(key) + " must be a string");
    }
    if (!allowEmpty && value->text.empty()) {
        return fail("manifest " + std::string(key) + " must not be empty");
    }
    return value->text;
}

Result<std::string> optionalString(const JsonValue& object,
                                   std::string_view key) {
    const JsonValue* value = object.member(key);
    if (!value) return std::string();
    if (value->type != JsonValue::Type::String) {
        return fail("manifest " + std::string(key) + " must be a string");
    }
    return value->text;
}

Result<long long> requireInteger(const JsonValue& object,
                                 std::string_view key) {
    const JsonValue* value = object.member(key);
    if (!value) return fail("manifest missing " + std::string(key));
    if (value->type != JsonValue::Type::Number) {
        return fail("manifest " + std::string(key) + " must be an integer");
    }
    const auto parsed = parseIntegerToken(value->text);
    if (!parsed) {
        return fail("manifest " + std::string(key) + " must be an integer");
    }
    return *parsed;
}

}  // namespace

bool isValidSha256Hex(std::string_view text) {
    if (text.size() != 64) return false;
    for (const char c : text) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

bool isValidAssetName(std::string_view name) {
    if (name.empty() || name == "." || name == "..") return false;
    for (const char c : name) {
        const unsigned char byte = static_cast<unsigned char>(c);
        if (c == '/' || c == '\\' || byte < 0x20 || byte == 0x7F) return false;
    }
    return true;
}

namespace {

Result<UpdateAsset> parseAsset(const JsonValue& value) {
    if (value.type != JsonValue::Type::Object) {
        return fail("manifest assets entries must be objects");
    }
    UpdateAsset asset;
    auto platform = requireString(value, "platform", false);
    if (!platform) return forwardError<UpdateAsset>(platform);
    asset.platform = std::move(*platform);
    auto arch = requireString(value, "arch", false);
    if (!arch) return forwardError<UpdateAsset>(arch);
    asset.arch = std::move(*arch);
    auto distro = optionalString(value, "distro");
    if (!distro) return forwardError<UpdateAsset>(distro);
    asset.distro = std::move(*distro);
    auto release = optionalString(value, "release");
    if (!release) return forwardError<UpdateAsset>(release);
    asset.release = std::move(*release);
    auto name = requireString(value, "name", false);
    if (!name) return forwardError<UpdateAsset>(name);
    asset.name = std::move(*name);
    auto url = requireString(value, "url", false);
    if (!url) return forwardError<UpdateAsset>(url);
    asset.url = std::move(*url);
    auto sha = requireString(value, "sha256", false);
    if (!sha) return forwardError<UpdateAsset>(sha);
    asset.sha256 = std::move(*sha);
    auto size = requireInteger(value, "size");
    if (!size) return forwardError<UpdateAsset>(size);
    asset.size = *size;
    if (!isHttpsUrl(asset.url)) {
        return fail("manifest asset url must use https://");
    }
    if (!isValidAssetName(asset.name)) {
        return fail("manifest asset name is invalid");
    }
    if (!isValidSha256Hex(asset.sha256)) {
        return fail("manifest asset sha256 must be 64 lowercase hex digits");
    }
    if (asset.size < 0) {
        return fail("manifest asset size must not be negative");
    }
    return asset;
}

}  // namespace

Result<UpdateManifest> parseUpdateManifest(std::string_view json) {
    JsonParser parser(json);
    auto parsed = parser.parse();
    if (!parsed) return fail("invalid manifest JSON: " + parsed.error().message);
    const JsonValue& root = *parsed;
    if (root.type != JsonValue::Type::Object) {
        return fail("manifest root must be an object");
    }

    auto schema = requireInteger(root, "schema");
    if (!schema) return forwardError<UpdateManifest>(schema);
    if (*schema != kSupportedManifestSchema) {
        return fail("unsupported manifest schema: " + std::to_string(*schema));
    }

    UpdateManifest manifest;
    manifest.schema = static_cast<int>(*schema);
    auto version = requireString(root, "version", false);
    if (!version) return forwardError<UpdateManifest>(version);
    if (!isValidNumericVersion(*version)) {
        return fail("manifest version is not numeric: " + *version);
    }
    manifest.version = std::move(*version);
    auto tag = requireString(root, "tag", false);
    if (!tag) return forwardError<UpdateManifest>(tag);
    manifest.tag = std::move(*tag);
    auto page = requireString(root, "page", false);
    if (!page) return forwardError<UpdateManifest>(page);
    if (!isHttpsUrl(*page)) return fail("manifest page must use https://");
    manifest.page = std::move(*page);
    auto publishedAt = optionalString(root, "published_at");
    if (!publishedAt) return forwardError<UpdateManifest>(publishedAt);
    manifest.publishedAt = std::move(*publishedAt);
    auto notes = optionalString(root, "notes");
    if (!notes) return forwardError<UpdateManifest>(notes);
    manifest.notes = std::move(*notes);

    const JsonValue* assets = root.member("assets");
    if (!assets) return fail("manifest missing assets");
    if (assets->type != JsonValue::Type::Array) {
        return fail("manifest assets must be an array");
    }
    if (assets->array.empty()) return fail("manifest has no assets");
    for (const JsonValue& entry : assets->array) {
        auto asset = parseAsset(entry);
        if (!asset) return forwardError<UpdateManifest>(asset);
        manifest.assets.push_back(std::move(*asset));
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
