// Clipboard policy and OSC 52 routing: primary selection availability and
// fallback to the ordinary clipboard, driven by an injected backend.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

#include "app/Clipboard.h"
#include "term/VTermEngine.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,   \
                         __LINE__, #cond);                                \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

#define CHECK_EQ_STR(actual, expected)                                    \
    do {                                                                  \
        const std::string a_ = (actual);                                  \
        const std::string e_ = (expected);                                \
        if (a_ != e_) {                                                   \
            std::fprintf(stderr, "%s:%d: expected \"%s\", got \"%s\"\n",   \
                         __FILE__, __LINE__, e_.c_str(), a_.c_str());     \
            ++gFailures;                                                  \
        }                                                                 \
    } while (0)

struct FakeClipboard {
    bool available = false;
    bool failSetPrimary = false;
    std::string clipboard;
    std::string primary;
    int setClipboardCalls = 0;
    int getClipboardCalls = 0;
    int setPrimaryCalls = 0;
    int getPrimaryCalls = 0;
    int availabilityCalls = 0;

    ClipboardBackend backend() {
        ClipboardBackend b;
        b.setClipboard = [this](std::string_view text) {
            ++setClipboardCalls;
            clipboard.assign(text);
            return true;
        };
        b.getClipboard = [this] {
            ++getClipboardCalls;
            return clipboard;
        };
        b.setPrimary = [this](std::string_view text) {
            ++setPrimaryCalls;
            if (failSetPrimary) return false;
            primary.assign(text);
            return true;
        };
        b.getPrimary = [this] {
            ++getPrimaryCalls;
            return primary;
        };
        b.primaryAvailable = [this] {
            ++availabilityCalls;
            return available;
        };
        return b;
    }
};

struct Engine {
    VTermEngine engine;
    std::string output;

    bool init(int cols, int rows) {
        std::string err;
        if (!engine.init(cols, rows,
                         [this](std::string_view bytes) {
                             output.append(bytes.data(), bytes.size());
                         },
                         &err)) {
            std::fprintf(stderr, "engine init failed: %s\n", err.c_str());
            return false;
        }
        return true;
    }

    void feed(std::string_view bytes) { engine.feed(bytes); }
};

std::string base64Encode(std::string_view input) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((input.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= input.size()) {
        const uint32_t v = (static_cast<uint8_t>(input[i]) << 16) |
                           (static_cast<uint8_t>(input[i + 1]) << 8) |
                           static_cast<uint8_t>(input[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back(kAlphabet[v & 0x3F]);
        i += 3;
    }
    const size_t rest = input.size() - i;
    if (rest == 1) {
        const uint32_t v = static_cast<uint8_t>(input[i]) << 16;
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out += "==";
    } else if (rest == 2) {
        const uint32_t v = (static_cast<uint8_t>(input[i]) << 16) |
                           (static_cast<uint8_t>(input[i + 1]) << 8);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::string osc52Set(std::string_view targets, std::string_view payload) {
    std::string seq = "\x1b]52;";
    seq += targets;
    seq.push_back(';');
    seq += base64Encode(payload);
    seq += "\x1b\\";
    return seq;
}

std::string osc52Query(std::string_view targets) {
    std::string seq = "\x1b]52;";
    seq += targets;
    seq += ";?\x1b\\";
    return seq;
}

void attach(Engine& t, SystemClipboard& clipboard) {
    t.engine.setClipboardHooks(clipboard.writer(), clipboard.reader());
    t.engine.setOsc52Mode(Osc52Mode::ReadWrite);
}

void testUnsupportedPrimaryMapsToClipboard() {
    FakeClipboard fake;
    fake.available = false;
    fake.clipboard = "clip";
    fake.primary = "stale-in-process";
    SystemClipboard clipboard(fake.backend());

    // Reads go straight to the clipboard; the fake primary is never queried.
    CHECK_EQ_STR(clipboard.read(VTermEngine::ClipboardTarget::Primary),
                 "clip");
    CHECK(fake.getPrimaryCalls == 0);
    CHECK(fake.getClipboardCalls == 1);

    // Writes go to the clipboard, not SDL's in-process primary string.
    clipboard.write(VTermEngine::ClipboardTarget::Primary, "new");
    CHECK_EQ_STR(fake.clipboard, "new");
    CHECK_EQ_STR(fake.primary, "stale-in-process");
    CHECK(fake.setPrimaryCalls == 0);
    CHECK(fake.setClipboardCalls == 1);

    clipboard.write(VTermEngine::ClipboardTarget::Clipboard, "plain");
    CHECK_EQ_STR(fake.clipboard, "plain");
    CHECK(fake.setClipboardCalls == 2);
    CHECK_EQ_STR(clipboard.read(VTermEngine::ClipboardTarget::Clipboard),
                 "plain");
}

void testSupportedPrimaryWritesPrimaryAndFallsBackOnFailure() {
    FakeClipboard fake;
    fake.available = true;
    fake.clipboard = "clip";
    fake.primary = "old";
    SystemClipboard clipboard(fake.backend());

    clipboard.write(VTermEngine::ClipboardTarget::Primary, "only-primary");
    CHECK_EQ_STR(fake.primary, "only-primary");
    CHECK_EQ_STR(fake.clipboard, "clip");
    CHECK(fake.setPrimaryCalls == 1);
    CHECK(fake.setClipboardCalls == 0);

    // SDL refusing the primary write must not drop the text.
    fake.failSetPrimary = true;
    clipboard.write(VTermEngine::ClipboardTarget::Primary, "rescued");
    CHECK_EQ_STR(fake.primary, "only-primary");
    CHECK_EQ_STR(fake.clipboard, "rescued");
    CHECK(fake.setPrimaryCalls == 2);
    CHECK(fake.setClipboardCalls == 1);

    // Clipboard writes never touch primary even when it exists.
    clipboard.write(VTermEngine::ClipboardTarget::Clipboard, "normal");
    CHECK_EQ_STR(fake.clipboard, "normal");
    CHECK_EQ_STR(fake.primary, "only-primary");
    CHECK(fake.setPrimaryCalls == 2);
    CHECK(fake.setClipboardCalls == 2);
}

void testSupportedPrimaryReadFallsBackWhenEmpty() {
    FakeClipboard fake;
    fake.available = true;
    fake.clipboard = "clip";
    fake.primary.clear();
    SystemClipboard clipboard(fake.backend());

    // Supported but empty primary -> clipboard fallback.
    CHECK_EQ_STR(clipboard.read(VTermEngine::ClipboardTarget::Primary),
                 "clip");
    CHECK(fake.getPrimaryCalls == 1);
    CHECK(fake.getClipboardCalls == 1);

    // Non-empty primary wins over the clipboard.
    fake.primary = "primary-text";
    CHECK_EQ_STR(clipboard.read(VTermEngine::ClipboardTarget::Primary),
                 "primary-text");
    CHECK(fake.getPrimaryCalls == 2);
    CHECK(fake.getClipboardCalls == 1);

    // Explicit Clipboard reads ignore primary.
    CHECK_EQ_STR(clipboard.read(VTermEngine::ClipboardTarget::Clipboard),
                 "clip");
    CHECK(fake.getPrimaryCalls == 2);
    CHECK(fake.getClipboardCalls == 2);
}

void testOsc52PrimaryTargetsWithProtocol() {
    Engine t;
    CHECK(t.init(20, 4));
    FakeClipboard fake;
    fake.available = true;
    fake.clipboard = "CLIP";
    fake.primary = "PRIM";
    SystemClipboard clipboard(fake.backend());
    attach(t, clipboard);

    // p and q write primary only; c writes clipboard only.
    t.feed(osc52Set("p", "one"));
    CHECK_EQ_STR(fake.primary, "one");
    CHECK_EQ_STR(fake.clipboard, "CLIP");
    CHECK(fake.setClipboardCalls == 0);

    t.feed(osc52Set("q", "two"));
    CHECK_EQ_STR(fake.primary, "two");
    CHECK(fake.setPrimaryCalls == 2);
    CHECK(fake.setClipboardCalls == 0);

    t.feed(osc52Set("c", "both"));
    CHECK_EQ_STR(fake.clipboard, "both");
    CHECK_EQ_STR(fake.primary, "two");
    CHECK(fake.setClipboardCalls == 1);

    // Queries follow the same policy, including the empty-primary fallback.
    fake.primary = "PQ";
    fake.clipboard = "CQ";
    t.output.clear();
    t.feed(osc52Query("p"));
    CHECK_EQ_STR(t.output, "\x1b]52;p;" + base64Encode("PQ") + "\x1b\\");

    fake.primary.clear();
    t.output.clear();
    t.feed(osc52Query("q"));
    CHECK_EQ_STR(t.output, "\x1b]52;q;" + base64Encode("CQ") + "\x1b\\");

    t.output.clear();
    t.feed(osc52Query("c"));
    CHECK_EQ_STR(t.output, "\x1b]52;c;" + base64Encode("CQ") + "\x1b\\");
}

void testOsc52PrimaryTargetsWithoutProtocol() {
    Engine t;
    CHECK(t.init(20, 4));
    FakeClipboard fake;
    fake.available = false;
    fake.clipboard = "CLIP";
    fake.primary = "in-process-stale";
    SystemClipboard clipboard(fake.backend());
    attach(t, clipboard);

    // Without a protocol, p/q writes reach the ordinary clipboard and never
    // SDL's fake primary.
    t.feed(osc52Set("p", "one"));
    CHECK_EQ_STR(fake.clipboard, "one");
    CHECK_EQ_STR(fake.primary, "in-process-stale");
    CHECK(fake.setPrimaryCalls == 0);

    t.feed(osc52Set("q", "two"));
    CHECK_EQ_STR(fake.clipboard, "two");
    CHECK(fake.setPrimaryCalls == 0);
    CHECK(fake.setClipboardCalls == 2);

    // Queries read the clipboard directly, without touching primary.
    fake.clipboard = "fallback";
    fake.primary.clear();
    fake.getPrimaryCalls = 0;
    fake.getClipboardCalls = 0;
    t.output.clear();
    t.feed(osc52Query("p"));
    CHECK_EQ_STR(t.output,
                 "\x1b]52;p;" + base64Encode("fallback") + "\x1b\\");
    CHECK(fake.getPrimaryCalls == 0);
    CHECK(fake.getClipboardCalls == 1);

    t.output.clear();
    t.feed(osc52Query("q"));
    CHECK_EQ_STR(t.output,
                 "\x1b]52;q;" + base64Encode("fallback") + "\x1b\\");
    CHECK(fake.getPrimaryCalls == 0);
    CHECK(fake.getClipboardCalls == 2);
}

}  // namespace

int main() {
    testUnsupportedPrimaryMapsToClipboard();
    testSupportedPrimaryWritesPrimaryAndFallsBackOnFailure();
    testSupportedPrimaryReadFallsBackWhenEmpty();
    testOsc52PrimaryTargetsWithProtocol();
    testOsc52PrimaryTargetsWithoutProtocol();

    if (gFailures) {
        std::fprintf(stderr, "%d clipboard test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all clipboard tests passed\n");
    return EXIT_SUCCESS;
}
