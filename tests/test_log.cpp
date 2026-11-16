// Log module: bracketed tags, level filtering, pid/tid context, the file sink
// with rotation, and the no-color-when-redirected rule. The tag spelling is
// load-bearing: Maple Mono only ligates the exact uppercase "[INFO]" form,
// and ANSI escapes must stay outside it.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#include "core/Log.h"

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

using Emit = void (*)();

// Runs `emit` with stderr pointed at a temporary file and stores what the
// logger wrote. The file is not a TTY, which is exactly the redirected case
// where escape codes must be absent. Returns false when the redirection
// itself is unavailable.
bool capture(Emit emit, std::string* out) {
    out->clear();
    std::fflush(stderr);
    FILE* tmp = std::tmpfile();
    if (tmp == nullptr) return false;

    const int saved = ::dup(STDERR_FILENO);
    if (saved < 0) {
        std::fclose(tmp);
        return false;
    }
    if (::dup2(::fileno(tmp), STDERR_FILENO) < 0) {
        ::close(saved);
        std::fclose(tmp);
        return false;
    }

    emit();

    std::fflush(stderr);
    ::dup2(saved, STDERR_FILENO);
    ::close(saved);

    std::rewind(tmp);
    char buffer[512];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), tmp)) > 0) {
        out->append(buffer, n);
    }
    std::fclose(tmp);
    return true;
}

std::filesystem::path testDir(const char* name) {
    std::error_code ec;
    const auto dir = std::filesystem::temp_directory_path() /
                     ("popterm-log-" + std::to_string(::getpid()) + "-" + name);
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::string readFile(const std::filesystem::path& path) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (file == nullptr) return {};
    std::string out;
    char buffer[512];
    size_t n = 0;
    while ((n = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
        out.append(buffer, n);
    }
    std::fclose(file);
    return out;
}

void testInfoLevelFiltersOnlyDebug() {
    pt::logSetLevel(2);
    std::string out;
    if (!capture(
            [] {
                pt::logDebug("debug {}", 1);
                pt::logInfo("info {}", 2);
                pt::logWarn("warn {}", 3);
                pt::logError("error {}", 4);
            },
            &out)) {
        CHECK(false);
        return;
    }

    CHECK(out.find("[INFO]") != std::string::npos);
    CHECK(out.find("info 2") != std::string::npos);
    CHECK(out.find("[WARN]") != std::string::npos);
    CHECK(out.find("warn 3") != std::string::npos);
    CHECK(out.find("[ERROR]") != std::string::npos);
    CHECK(out.find("error 4") != std::string::npos);
    CHECK(out.find("[DEBUG]") == std::string::npos);
    // Process and thread context on every line.
    CHECK(out.find("[pid ") != std::string::npos);
    CHECK(out.find(std::to_string(::getpid())) != std::string::npos);
    CHECK(out.find(" tid ") != std::string::npos);
    // The old lowercase tags must not come back.
    CHECK(out.find("[info]") == std::string::npos);
    CHECK(out.find("[error]") == std::string::npos);
    // stderr is a file here: no ANSI escapes.
    CHECK(out.find('\x1b') == std::string::npos);
}

void testDebugLevelEmitsDebug() {
    pt::logSetLevel(3);
    std::string out;
    if (!capture([] { pt::logDebug("value {}", 42); }, &out)) {
        CHECK(false);
        return;
    }
    CHECK(out.find("[DEBUG]") != std::string::npos);
    CHECK(out.find("value 42") != std::string::npos);
    CHECK(out.find('\x1b') == std::string::npos);
}

void testWarnLevel() {
    pt::logSetLevel(1);
    std::string out;
    if (!capture(
            [] {
                pt::logInfo("hidden");
                pt::logWarn("visible");
            },
            &out)) {
        CHECK(false);
        return;
    }
    CHECK(out.find("[WARN]") != std::string::npos);
    CHECK(out.find("visible") != std::string::npos);
    CHECK(out.find("hidden") == std::string::npos);
}

void testErrorsIgnoreTheLevel() {
    pt::logSetLevel(-1);
    std::string out;
    if (!capture(
            [] {
                pt::logInfo("hidden");
                pt::logError("always");
            },
            &out)) {
        CHECK(false);
        return;
    }
    CHECK(out.find("[ERROR]") != std::string::npos);
    CHECK(out.find("always") != std::string::npos);
    CHECK(out.find("hidden") == std::string::npos);
}

void testFileSink() {
    const auto dir = testDir("sink");
    const auto path = dir / "popterm.log";

    pt::logSetLevel(2);
    const auto opened = pt::logSetFile(path.string());
    CHECK(opened.has_value());
    CHECK(pt::logFile() == path.string());

    std::string ignored;
    CHECK(capture(
        [] {
            pt::logInfo("file sink {}", 7);
            pt::logWarn("warning");
            pt::logError("failure");
        },
        &ignored));

    pt::logSetFile("");
    CHECK(pt::logFile().empty());

    const std::string content = readFile(path);
    CHECK(content.find("[INFO]") != std::string::npos);
    CHECK(content.find("file sink 7") != std::string::npos);
    CHECK(content.find("[WARN]") != std::string::npos);
    CHECK(content.find("[ERROR]") != std::string::npos);
    CHECK(content.find("[pid ") != std::string::npos);
    CHECK(content.find(" tid ") != std::string::npos);
    // File lines carry the date and milliseconds; terminal lines only HH:MM:SS.
    CHECK(content.find(".") != std::string::npos);
    CHECK(content.find('\x1b') == std::string::npos);

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void testFileSinkFailure() {
    // /dev/null is a character device, so it cannot contain a child entry.
    const auto opened = pt::logSetFile("/dev/null/popterm.log");
    CHECK(!opened.has_value());
    CHECK(pt::logFile().empty());
}

void testRotationOnOpen() {
    const auto dir = testDir("rotate");
    const auto path = dir / "popterm.log";
    {
        FILE* file = std::fopen(path.c_str(), "wb");
        CHECK(file != nullptr);
        if (file != nullptr) {
            CHECK(std::fseek(file, 6 * 1024 * 1024 - 1, SEEK_SET) == 0);
            CHECK(std::fputc('\0', file) != EOF);
            std::fclose(file);
        }
    }

    const auto opened = pt::logSetFile(path.string());
    CHECK(opened.has_value());
    CHECK(std::filesystem::exists(path.string() + ".1"));
    pt::logSetFile("");

    const std::string content = readFile(path);
    CHECK(content.empty());

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void testResolvePath() {
    std::string oldValue;
    bool hadValue = false;
    if (const char* value = std::getenv("POPTERM_LOG_FILE")) {
        hadValue = true;
        oldValue = value;
    }

    ::setenv("POPTERM_LOG_FILE", "none", 1);
    CHECK(pt::logResolvePath().empty());
    ::setenv("POPTERM_LOG_FILE", "0", 1);
    CHECK(pt::logResolvePath().empty());
    ::setenv("POPTERM_LOG_FILE", "/tmp/popterm-test.log", 1);
    CHECK(pt::logResolvePath() == "/tmp/popterm-test.log");

    ::unsetenv("POPTERM_LOG_FILE");
    const char* home = std::getenv("HOME");
    if (home != nullptr && *home != '\0') {
        const std::string path = pt::logResolvePath();
#if defined(__APPLE__)
        CHECK(path.find("/Library/Logs/popterm/popterm.log") !=
              std::string::npos);
#else
        CHECK(path.find("/popterm/popterm.log") != std::string::npos);
#endif
    }

    if (hadValue) {
        ::setenv("POPTERM_LOG_FILE", oldValue.c_str(), 1);
    } else {
        ::unsetenv("POPTERM_LOG_FILE");
    }
}

}  // namespace

int main() {
    // tmpfile()/dup() can fail in an unusually locked-down sandbox; the skip
    // convention lets CTest report that instead of a false failure.
    std::string probe;
    if (!capture([] {}, &probe)) {
        std::fprintf(stderr, "cannot capture stderr; skipping\n");
        return 77;
    }

    testInfoLevelFiltersOnlyDebug();
    testDebugLevelEmitsDebug();
    testWarnLevel();
    testErrorsIgnoreTheLevel();
    testFileSink();
    testFileSinkFailure();
    testRotationOnOpen();
    testResolvePath();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
