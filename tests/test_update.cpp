// Update manifest, version comparison, config keys and --check-update logic.
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>

#include "app/Config.h"
#include "app/ConfigSchema.h"
#include "app/ThemeSelection.h"
#include "app/UpdateCheck.h"
#include "app/UpdateManifest.h"
#include "core/HttpUrl.h"
#include "core/Semver.h"
#include "platform/HttpClient.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
                         __LINE__, #cond);                              \
            ++gFailures;                                                \
        }                                                               \
    } while (0)

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

void writeAll(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

constexpr const char* kValidManifest = R"JSON({
  "schema": 1,
  "version": "0.0.3",
  "tag": "v0.0.3",
  "page": "https://github.com/kali20177/popterm/releases/tag/v0.0.3",
  "published_at": "2026-12-25T00:00:00Z",
  "notes": "line one\nline two \u4e2d\u6587",
  "assets": [
    {
      "platform": "macos",
      "arch": "arm64",
      "name": "popterm-0.0.3-macos-arm64.dmg",
      "url": "https://github.com/kali20177/popterm/releases/download/v0.0.3/popterm-0.0.3-macos-arm64.dmg",
      "sha256": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
      "size": 4192725
    },
    {
      "platform": "linux",
      "arch": "amd64",
      "distro": "ubuntu",
      "release": "26.04",
      "name": "popterm_0.0.3_amd64_ubuntu26.04.deb",
      "url": "https://github.com/kali20177/popterm/releases/download/v0.0.3/popterm_0.0.3_amd64_ubuntu26.04.deb",
      "sha256": "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210",
      "size": 1256566
    }
  ]
})JSON";

class FakeHttp final : public HttpClient {
public:
    Result<std::string> get(std::string_view url, std::size_t maxBytes,
                            int timeoutMs) override {
        lastUrl = std::string(url);
        lastMaxBytes = maxBytes;
        lastTimeoutMs = timeoutMs;
        return getResult;
    }

    Result<void> download(
        std::string_view url, const std::string& destPath, long long maxBytes,
        int timeoutMs,
        std::function<bool(long long, long long)> onProgress) override {
        (void)url;
        (void)destPath;
        (void)maxBytes;
        (void)timeoutMs;
        (void)onProgress;
        return fail("unused");
    }

    Result<std::string> getResult = std::string("{}");
    std::string lastUrl;
    std::size_t lastMaxBytes = 0;
    int lastTimeoutMs = 0;
};

void testVersions() {
    CHECK(isValidNumericVersion("0.0.3"));
    CHECK(isValidNumericVersion("1.2"));
    CHECK(isValidNumericVersion("2026.12.25"));
    CHECK(!isValidNumericVersion(""));
    CHECK(!isValidNumericVersion("v0.0.3"));
    CHECK(!isValidNumericVersion("0..3"));
    CHECK(!isValidNumericVersion("0.0.3-rc1"));
    CHECK(!isValidNumericVersion("0.0.x"));

    CHECK(compareVersions("0.0.10", "0.0.9") > 0);
    CHECK(compareVersions("0.0.9", "0.0.10") < 0);
    CHECK(compareVersions("1.0", "1.0.0") == 0);
    CHECK(compareVersions("1.0.0", "1.0") == 0);
    CHECK(compareVersions("01.02", "1.2") == 0);
    CHECK(compareVersions("2.0", "1.99.99") > 0);

    CHECK(isNewerVersion("0.0.3", "0.0.2"));
    CHECK(!isNewerVersion("0.0.2", "0.0.2"));
    CHECK(!isNewerVersion("0.0.1", "0.0.2"));
    CHECK(!isNewerVersion("not-a-version", "0.0.2"));
    CHECK(!isNewerVersion("0.0.3", ""));
}

void testHttpsUrls() {
    CHECK(isHttpsUrl("https://example.com/update.json"));
    CHECK(isHttpsUrl("HTTPS://Example.COM/a/b?x=1"));
    CHECK(isHttpsUrl("https://127.0.0.1:8443/x"));
    CHECK(isHttpsUrl("https://[::1]/x"));
    CHECK(!isHttpsUrl("http://example.com/update.json"));
    CHECK(!isHttpsUrl("file:///tmp/update.json"));
    CHECK(!isHttpsUrl("https://"));
    CHECK(!isHttpsUrl("https:///update.json"));
    CHECK(!isHttpsUrl("https://?x"));
    CHECK(!isHttpsUrl("https://example.com/with space"));
    CHECK(!isHttpsUrl("https://user:pass@example.com/x"));
    CHECK(!isHttpsUrl(""));
}

void testConfigKeys() {
    const Config defaults = defaultConfig();
    CHECK(defaults.updateCheck);
    CHECK(defaults.updateUrl.empty());

    const std::string file = "/tmp/popterm-update-config.toml";
    writeAll(file,
             "[update]\n"
             "check = false\n"
             "url = \"https://mirror.example.invalid/update.json\"\n");
    auto loaded = Config::load(file);
    CHECK(loaded.has_value());
    if (loaded) {
        CHECK(!loaded->config.updateCheck);
        CHECK(loaded->config.updateUrl ==
              "https://mirror.example.invalid/update.json");
        CHECK(loaded->warnings.empty());
    }
    std::remove(file.c_str());
    std::remove((file + ".bak").c_str());

    writeAll(file,
             "[update]\n"
             "url = \"http://mirror.example.invalid/update.json\"\n");
    auto invalid = Config::load(file);
    CHECK(invalid.has_value());
    if (invalid) {
        CHECK(invalid->config.updateUrl.empty());
        CHECK(contains(invalid->warnings, "update.url"));
        CHECK(contains(invalid->warnings, "https://"));
    }
    std::remove(file.c_str());
    std::remove((file + ".bak").c_str());

    Config bad = defaultConfig();
    bad.updateUrl = "ftp://example.invalid/update.json";
    CHECK(contains(validateSettings(bad, false), "https://"));
    CHECK(contains(validateSettings(bad, true), "https://"));
    bad.updateUrl = "https://example.invalid/update.json";
    CHECK(validateSettings(bad, false).empty());

    auto defaultUrl = resolveUpdateManifestUrl(defaultConfig());
    CHECK(defaultUrl.has_value());
    if (defaultUrl) CHECK(*defaultUrl == kDefaultUpdateManifestUrl);
    Config override = defaultConfig();
    override.updateUrl = "https://mirror.example.invalid/update.json";
    auto overrideUrl = resolveUpdateManifestUrl(override);
    CHECK(overrideUrl.has_value());
    if (overrideUrl) CHECK(*overrideUrl == override.updateUrl);
    Config invalidConfig = defaultConfig();
    invalidConfig.updateUrl = "http://example.invalid/update.json";
    CHECK(!resolveUpdateManifestUrl(invalidConfig).has_value());
}

void testManifestValid() {
    auto parsed = parseUpdateManifest(kValidManifest);
    CHECK(parsed.has_value());
    if (!parsed) return;
    CHECK(parsed->schema == 1);
    CHECK(parsed->version == "0.0.3");
    CHECK(parsed->tag == "v0.0.3");
    CHECK(parsed->page ==
          "https://github.com/kali20177/popterm/releases/tag/v0.0.3");
    CHECK(parsed->publishedAt == "2026-12-25T00:00:00Z");
    CHECK(parsed->notes == "line one\nline two \xE4\xB8\xAD\xE6\x96\x87");
    CHECK(parsed->assets.size() == 2);
    const UpdateAsset* mac =
        findUpdateAsset(*parsed, UpdateTarget{"macos", "arm64", "", ""});
    CHECK(mac != nullptr);
    if (mac) {
        CHECK(mac->target.distro.empty());
        CHECK(mac->target.release.empty());
        CHECK(mac->size == 4192725);
    }
    const UpdateAsset* deb = findUpdateAsset(
        *parsed, UpdateTarget{"linux", "amd64", "ubuntu", "26.04"});
    CHECK(deb != nullptr);
    if (deb) {
        CHECK(deb->name == "popterm_0.0.3_amd64_ubuntu26.04.deb");
        CHECK(deb->sha256.starts_with("fedcba"));
    }
    CHECK(findUpdateAsset(*parsed,
                          UpdateTarget{"linux", "amd64", "ubuntu", "24.04"}) ==
          nullptr);

    auto noNotes = parseUpdateManifest(
        R"({"schema":1,"version":"1.0","tag":"v1.0","page":"https://example.com/x",
            "assets":[{"platform":"linux","arch":"amd64","name":"a.deb",
            "url":"https://example.com/a.deb","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","size":1}]})");
    CHECK(noNotes.has_value());
    if (noNotes) CHECK(noNotes->notes.empty());
}

void expectInvalidManifest(const char* json, const char* label) {
    auto parsed = parseUpdateManifest(json);
    if (parsed) {
        std::fprintf(stderr, "manifest unexpectedly accepted: %s\n", label);
        ++gFailures;
    }
}

void testManifestInvalid() {
    expectInvalidManifest("not json", "not json");
    expectInvalidManifest("[]", "array root");
    expectInvalidManifest(R"({"version":"0.0.3"})", "missing schema");
    expectInvalidManifest(
        R"({"schema":2,"version":"0.0.3","tag":"v0.0.3","page":"https://example.com/x","assets":[]})",
        "unsupported schema");
    expectInvalidManifest(
        R"({"schema":1,"version":"0.0.3","tag":"v0.0.3","page":"http://example.com/x","assets":[]})",
        "http page");
    expectInvalidManifest(
        R"({"schema":1,"version":"v0.0.3","tag":"v0.0.3","page":"https://example.com/x","assets":[{"platform":"linux","arch":"amd64","name":"a","url":"https://example.com/a","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","size":1}]})",
        "invalid version");
    expectInvalidManifest(
        R"({"schema":1,"version":"0.0.3","tag":"v0.0.3","page":"https://example.com/x","assets":[]})",
        "empty assets");
    expectInvalidManifest(
        R"({"schema":1,"version":"0.0.3","tag":"v0.0.3","page":"https://example.com/x","assets":[{"platform":"linux","arch":"amd64","name":"a","url":"http://example.com/a","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","size":1}]})",
        "http asset url");
    expectInvalidManifest(
        R"({"schema":1,"version":"0.0.3","tag":"v0.0.3","page":"https://example.com/x","assets":[{"platform":"linux","arch":"amd64","name":"a","url":"https://example.com/a","sha256":"ABCDEF0123456789abcdef0123456789abcdef0123456789abcdef0123456789","size":1}]})",
        "uppercase sha");
    expectInvalidManifest(
        R"({"schema":1,"version":"0.0.3","tag":"v0.0.3","page":"https://example.com/x","assets":[{"platform":"linux","arch":"amd64","name":"../a","url":"https://example.com/a","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","size":1}]})",
        "path traversal name");
    expectInvalidManifest(
        R"({"schema":1,"version":"0.0.3","tag":"v0.0.3","page":"https://example.com/x","assets":[{"platform":"linux","arch":"amd64","name":"a","url":"https://example.com/a","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","size":-1}]})",
        "negative size");
    expectInvalidManifest(
        R"({"schema":1,"version":"0.0.3","tag":"v0.0.3","page":"https://example.com/x","notes":3,"assets":[{"platform":"linux","arch":"amd64","name":"a","url":"https://example.com/a","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","size":1}]})",
        "notes type");
    expectInvalidManifest(
        R"({"schema":1,"schema":1,"version":"0.0.3","tag":"v0.0.3","page":"https://example.com/x","assets":[{"platform":"linux","arch":"amd64","name":"a","url":"https://example.com/a","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","size":1}]})",
        "duplicate key");
}

void testCheckFlow() {
    FakeHttp http;
    http.getResult = std::string(kValidManifest);
    auto result = checkForUpdates("0.0.2", kDefaultUpdateManifestUrl, http);
    CHECK(result.has_value());
    if (result) {
        CHECK(result->updateAvailable);
        CHECK(result->currentVersion == "0.0.2");
        CHECK(result->manifest.version == "0.0.3");
        CHECK(result->manifest.page ==
              "https://github.com/kali20177/popterm/releases/tag/v0.0.3");
        CHECK(!result->manifest.notes.empty());
        const std::string out = formatUpdateCheckOutput(*result);
        CHECK(contains(out, "popterm 0.0.2\n"));
        CHECK(contains(out, "latest 0.0.3\n"));
        CHECK(contains(out, "update available: https://github.com/"));
    }
    CHECK(http.lastUrl == kDefaultUpdateManifestUrl);
    CHECK(http.lastMaxBytes == kMaxUpdateManifestBytes);
    CHECK(http.lastTimeoutMs == kUpdateManifestTimeoutMs);

    http.getResult = std::string(kValidManifest);
    auto current = checkForUpdates("0.0.3", kDefaultUpdateManifestUrl, http);
    CHECK(current.has_value());
    if (current) {
        CHECK(!current->updateAvailable);
        const std::string out = formatUpdateCheckOutput(*current);
        CHECK(contains(out, "up to date\n"));
        CHECK(!contains(out, "update available"));
    }

    http.getResult = fail("connection refused");
    auto failed = checkForUpdates("0.0.2", kDefaultUpdateManifestUrl, http);
    CHECK(!failed.has_value());
    if (!failed) CHECK(contains(failed.error().message, "connection refused"));

    FakeHttp unused;
    auto insecure = checkForUpdates("0.0.2", "http://example.com/u.json", unused);
    CHECK(!insecure.has_value());
    CHECK(unused.lastUrl.empty());
}

}  // namespace

int main() {
    testVersions();
    testHttpsUrls();
    testConfigKeys();
    testManifestValid();
    testManifestInvalid();
    testCheckFlow();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("update tests passed\n");
    return 0;
}
