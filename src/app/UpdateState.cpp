#include "app/UpdateState.h"

#include <sys/stat.h>

#include <cerrno>
#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>

#include "core/HttpUrl.h"
#include "core/Log.h"
#include "core/Semver.h"

namespace pt {
namespace {

constexpr const char* kStateHeader = "popterm-update-state 1";

constexpr char kBase64Alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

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

int base64Value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool base64Decode(std::string_view input, std::string* out) {
    if (input.size() % 4 != 0) return false;
    out->clear();
    out->reserve(input.size() / 4 * 3);
    for (std::size_t i = 0; i < input.size(); i += 4) {
        const char c0 = input[i];
        const char c1 = input[i + 1];
        const char c2 = input[i + 2];
        const char c3 = input[i + 3];
        const int v0 = base64Value(c0);
        const int v1 = base64Value(c1);
        if (v0 < 0 || v1 < 0) return false;
        const bool pad2 = c2 == '=';
        const bool pad3 = c3 == '=';
        if (pad2 && !pad3) return false;
        if ((pad2 || pad3) && i + 4 != input.size()) return false;
        const int v2 = pad2 ? 0 : base64Value(c2);
        const int v3 = pad3 ? 0 : base64Value(c3);
        if (v2 < 0 || v3 < 0) return false;
        const unsigned int triple =
            (static_cast<unsigned int>(v0) << 18) |
            (static_cast<unsigned int>(v1) << 12) |
            (static_cast<unsigned int>(v2) << 6) |
            static_cast<unsigned int>(v3);
        out->push_back(static_cast<char>((triple >> 16) & 0xFF));
        if (!pad2) out->push_back(static_cast<char>((triple >> 8) & 0xFF));
        if (!pad3) out->push_back(static_cast<char>(triple & 0xFF));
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

bool parseI64(std::string_view text, std::int64_t* value) {
    if (text.empty()) return false;
    std::int64_t parsed = 0;
    const auto result =
        std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size()) {
        return false;
    }
    *value = parsed;
    return true;
}

std::string homeDir() {
    const char* home = std::getenv("HOME");
    return (home && *home) ? std::string(home) : std::string();
}

}  // namespace

std::string defaultUpdateStatePath() {
#ifdef __APPLE__
    const std::string home = homeDir();
    if (!home.empty()) {
        return home + "/Library/Application Support/popterm/update-state";
    }
    return "/tmp/popterm/update-state";
#else
    if (const char* xdg = std::getenv("XDG_STATE_HOME")) {
        if (*xdg != '\0') return std::string(xdg) + "/popterm/update-state";
    }
    const std::string home = homeDir();
    if (!home.empty()) {
        return home + "/.local/state/popterm/update-state";
    }
    return "/tmp/popterm/update-state";
#endif
}

std::string defaultUpdateCacheDir() {
#ifdef __APPLE__
    const std::string home = homeDir();
    if (!home.empty()) return home + "/Library/Caches/popterm/update";
    return "/tmp/popterm/update";
#else
    if (const char* xdg = std::getenv("XDG_CACHE_HOME")) {
        if (*xdg != '\0') return std::string(xdg) + "/popterm/update";
    }
    const std::string home = homeDir();
    if (!home.empty()) return home + "/.cache/popterm/update";
    return "/tmp/popterm/update";
#endif
}

Result<UpdateState> loadUpdateState(const std::string& path) {
    UpdateState state;
    if (path.empty()) return state;
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        if (ec) return fail("cannot inspect " + path + ": " + ec.message());
        return state;
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) return fail("cannot read " + path + ": " + std::strerror(errno));
    std::string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
    if (in.bad()) return fail("cannot read " + path + ": read failed");

    bool headerSeen = false;
    std::string notesB64;
    std::size_t lineStart = 0;
    while (lineStart <= content.size()) {
        std::size_t lineEnd = content.find('\n', lineStart);
        if (lineEnd == std::string::npos) lineEnd = content.size();
        std::string_view line(content.data() + lineStart, lineEnd - lineStart);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        lineStart = lineEnd + 1;
        if (line.empty()) continue;
        if (!headerSeen) {
            if (line != kStateHeader) return fail("unknown update state format");
            headerSeen = true;
            continue;
        }
        const std::size_t space = line.find(' ');
        if (space == std::string_view::npos) {
            return fail("malformed update state line");
        }
        const std::string_view key = line.substr(0, space);
        const std::string_view value = line.substr(space + 1);
        if (key == "last_success_ms") {
            if (!parseI64(value, &state.lastSuccessMs) ||
                state.lastSuccessMs < 0) {
                return fail("invalid last_success_ms in update state");
            }
        } else if (key == "latest_version") {
            if (!isValidNumericVersion(value)) {
                return fail("invalid latest_version in update state");
            }
            state.latestVersion = std::string(value);
        } else if (key == "page_url") {
            if (!isHttpsUrl(value)) {
                return fail("invalid page_url in update state");
            }
            state.pageUrl = std::string(value);
        } else if (key == "notes") {
            notesB64 = std::string(value);
        } else if (key == "asset_name") {
            state.assetName = std::string(value);
        } else if (key == "asset_url") {
            state.assetUrl = std::string(value);
        } else if (key == "asset_sha256") {
            state.assetSha256 = std::string(value);
        } else if (key == "asset_size") {
            std::int64_t size = 0;
            if (!parseI64(value, &size) || size < 0) {
                return fail("invalid asset_size in update state");
            }
            state.assetSize = size;
        }
    }
    if (!headerSeen) return fail("empty update state file");
    if (!notesB64.empty() && !base64Decode(notesB64, &state.notes)) {
        return fail("invalid notes in update state");
    }
    if (state.latestVersion.empty()) {
        state.pageUrl.clear();
        state.notes.clear();
    }
    if (!state.assetName.empty()) {
        if (!validAssetName(state.assetName) ||
            !isHttpsUrl(state.assetUrl) ||
            !isLowerHex64(state.assetSha256) || state.assetSize < 0) {
            return fail("invalid asset metadata in update state");
        }
    } else if (!state.assetUrl.empty() || !state.assetSha256.empty() ||
               state.assetSize != 0) {
        return fail("incomplete asset metadata in update state");
    }
    return state;
}

Result<void> saveUpdateState(const std::string& path, const UpdateState& state) {
    if (path.empty()) return fail("no update state path");
    std::error_code ec;
    const std::filesystem::path target(path);
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
        if (ec) {
            return fail("cannot create state directory: " + ec.message(),
                        ec.value());
        }
    }
    std::string content;
    content += kStateHeader;
    content += "\nlast_success_ms " + std::to_string(state.lastSuccessMs);
    if (!state.latestVersion.empty()) {
        content += "\nlatest_version " + state.latestVersion;
    }
    if (!state.pageUrl.empty()) {
        content += "\npage_url " + state.pageUrl;
    }
    if (!state.notes.empty()) {
        content += "\nnotes " + base64Encode(state.notes);
    }
    if (!state.assetName.empty()) {
        content += "\nasset_name " + state.assetName;
        content += "\nasset_url " + state.assetUrl;
        content += "\nasset_sha256 " + state.assetSha256;
        content += "\nasset_size " + std::to_string(state.assetSize);
    }
    content += "\n";

    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return fail("cannot write " + tmp + ": " + std::strerror(errno));
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        if (!out) {
            out.close();
            std::remove(tmp.c_str());
            return fail("write failed: " + tmp);
        }
    }
    (void)::chmod(tmp.c_str(), 0600);
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        const int code = errno;
        std::remove(tmp.c_str());
        return fail(std::string("rename failed: ") + std::strerror(code), code);
    }
    return {};
}

}  // namespace pt
