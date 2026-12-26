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
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "app/UpdateManifest.h"
#include "core/Base64.h"
#include "core/HttpUrl.h"
#include "core/Log.h"
#include "core/Semver.h"

namespace pt {
namespace {

constexpr const char* kStateHeader = "popterm-update-state 1";


std::optional<std::int64_t> parseI64(std::string_view text) {
    if (text.empty()) return std::nullopt;
    std::int64_t parsed = 0;
    const auto result =
        std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result.ec != std::errc() || result.ptr != text.data() + text.size()) {
        return std::nullopt;
    }
    return parsed;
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
            const auto parsed = parseI64(value);
            if (!parsed || *parsed < 0) {
                return fail("invalid last_success_ms in update state");
            }
            state.lastSuccessMs = *parsed;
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
            state.asset.name = std::string(value);
        } else if (key == "asset_url") {
            state.asset.url = std::string(value);
        } else if (key == "asset_sha256") {
            state.asset.sha256 = std::string(value);
        } else if (key == "asset_size") {
            const auto parsed = parseI64(value);
            if (!parsed || *parsed < 0) {
                return fail("invalid asset_size in update state");
            }
            state.asset.size = *parsed;
        }
    }
    if (!headerSeen) return fail("empty update state file");
    if (!notesB64.empty()) {
        auto decoded = base64Decode(notesB64);
        if (!decoded) return fail("invalid notes in update state");
        state.notes = std::move(*decoded);
    }
    if (state.latestVersion.empty()) {
        state.pageUrl.clear();
        state.notes.clear();
    }
    if (!state.asset.name.empty()) {
        if (!isValidAssetName(state.asset.name) ||
            !isHttpsUrl(state.asset.url) ||
            !isValidSha256Hex(state.asset.sha256) ||
            state.asset.size <= 0) {
            return fail("invalid asset metadata in update state");
        }
    } else if (!state.asset.url.empty() || !state.asset.sha256.empty() ||
               state.asset.size != 0) {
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
    if (!state.asset.name.empty()) {
        content += "\nasset_name " + state.asset.name;
        content += "\nasset_url " + state.asset.url;
        content += "\nasset_sha256 " + state.asset.sha256;
        content += "\nasset_size " + std::to_string(state.asset.size);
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
