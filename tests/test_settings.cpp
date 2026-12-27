// SettingsWindow header-drag state: the 4 pt threshold, disabled fallback and
// ImGui mouse reset after a compositor move that swallows the pointer-up.
//
// SDL runs with its dummy video driver, so no display or compositor is needed.
#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "app/ConfigSchema.h"
#include "app/SystemFonts.h"
#include "app/ThemeSelection.h"
#include "core/Memory.h"
#include "ui/FontMappings.h"
#include "ui/SettingsCapabilities.h"
#include "ui/SettingsGlyphs.h"
#include "ui/SettingsWindow.h"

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

class Harness {
public:
    explicit Harness(SettingsWindow& settings)
        : settings_(settings),
          windowId_(SDL_GetWindowID(settings.window())) {}

    void motion(float x, float y) {
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = windowId_;
        event.motion.which = 0;
        event.motion.x = x;
        event.motion.y = y;
        settings_.processEvent(event);
        settle();
    }

    void button(float x, float y, bool down) {
        SDL_Event event{};
        event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN
                          : SDL_EVENT_MOUSE_BUTTON_UP;
        event.button.windowID = windowId_;
        event.button.which = 0;
        event.button.button = SDL_BUTTON_LEFT;
        event.button.down = down;
        event.button.clicks = 1;
        event.button.x = x;
        event.button.y = y;
        settings_.processEvent(event);
        settle();
    }

    void frame() {
        const SettingsWindow::FrameResult result =
            settings_.frame(&draft_, "");
        CHECK(!result.close);
    }

    void textInput(const char* utf8) {
        SDL_Event event{};
        event.type = SDL_EVENT_TEXT_INPUT;
        event.text.windowID = windowId_;
        event.text.text = utf8;
        settings_.processEvent(event);
        settle();
    }

    void settle() {
        frame();
        frame();
    }

    Config& draft() { return draft_; }

private:
    SettingsWindow& settings_;
    Uint32 windowId_;
    Config draft_ = defaultConfig();
};

std::vector<std::uint32_t> decodeUtf8(std::string_view text) {
    std::vector<std::uint32_t> out;
    std::size_t i = 0;
    while (i < text.size()) {
        const unsigned char lead = static_cast<unsigned char>(text[i]);
        std::uint32_t cp = 0;
        std::size_t extra = 0;
        if (lead < 0x80) {
            cp = lead;
        } else if ((lead & 0xE0) == 0xC0) {
            cp = lead & 0x1Fu;
            extra = 1;
        } else if ((lead & 0xF0) == 0xE0) {
            cp = lead & 0x0Fu;
            extra = 2;
        } else if ((lead & 0xF8) == 0xF0) {
            cp = lead & 0x07u;
            extra = 3;
        } else {
            ++i;
            continue;
        }
        bool valid = i + extra < text.size();
        for (std::size_t j = 1; valid && j <= extra; ++j) {
            const unsigned char cont =
                static_cast<unsigned char>(text[i + j]);
            if ((cont & 0xC0) != 0x80) {
                valid = false;
                break;
            }
            cp = (cp << 6) | (cont & 0x3Fu);
        }
        if (!valid) {
            ++i;
            continue;
        }
        i += extra + 1;
        out.push_back(cp);
    }
    return out;
}

std::string encodeUtf8(std::uint32_t cp) {
    std::string out;
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

bool isWhitespace(std::uint32_t cp) {
    return cp <= 0x20 || cp == 0x7F;
}

constexpr float kHeaderX = 400.0f;
constexpr float kHeaderY = 30.0f;

void testThresholdAndDisabledMode() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);

    int calls = 0;
    SettingsWindow::WindowDragMode mode =
        SettingsWindow::WindowDragMode::Disabled;
    settings.setWindowMoveCallback(
        [&calls, &mode](SDL_Window*) {
            ++calls;
            return mode;
        });

    Harness h(settings);
    h.frame();
    h.motion(kHeaderX, kHeaderY);
    h.button(kHeaderX, kHeaderY, true);
    CHECK(calls == 0);

    // A 2 pt wobble stays below the threshold.
    h.motion(kHeaderX + 2.0f, kHeaderY);
    CHECK(calls == 0);

    // Crossing 4 pt invokes the callback once; Disabled does not arm a drag.
    h.motion(kHeaderX + 5.0f, kHeaderY);
    CHECK(calls == 1);
    h.motion(kHeaderX + 20.0f, kHeaderY);
    CHECK(calls == 1);

    h.button(kHeaderX + 20.0f, kHeaderY, false);
    h.motion(kHeaderX, kHeaderY);
    CHECK(calls == 1);

    // Every new press gets its own threshold, including without a callback.
    settings.setWindowMoveCallback(nullptr);
    h.button(kHeaderX, kHeaderY, true);
    h.motion(kHeaderX + 5.0f, kHeaderY);
    h.button(kHeaderX + 5.0f, kHeaderY, false);

    settings.shutdown();
}

void testCompositorMoveResetsImGuiMouse() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);

    int calls = 0;
    SettingsWindow::WindowDragMode mode =
        SettingsWindow::WindowDragMode::Compositor;
    settings.setWindowMoveCallback(
        [&calls, &mode](SDL_Window*) {
            ++calls;
            return mode;
        });

    Harness h(settings);
    h.frame();
    h.motion(kHeaderX, kHeaderY);
    h.button(kHeaderX, kHeaderY, true);
    h.motion(kHeaderX + 5.0f, kHeaderY);
    CHECK(calls == 1);

    // The compositor move swallowed the pointer-up: no release event arrives.
    // The mouse state was cleared, so a fresh press still starts a new drag.
    h.motion(kHeaderX, kHeaderY);
    h.button(kHeaderX, kHeaderY, true);
    CHECK(calls == 1);
    h.motion(kHeaderX + 5.0f, kHeaderY);
    CHECK(calls == 2);

    // Releasing the second gesture returns to idle.
    h.button(kHeaderX + 5.0f, kHeaderY, false);
    h.motion(kHeaderX, kHeaderY);
    h.button(kHeaderX, kHeaderY, true);
    h.motion(kHeaderX + 2.0f, kHeaderY);
    CHECK(calls == 2);
    h.button(kHeaderX + 2.0f, kHeaderY, false);

    settings.shutdown();
}

// The popup's stale anchor rect still names the old display, but the usable
// bounds passed for the current display cap the settings size and keep the
// panel on that display.
void testInitFollowsCurrentDisplayBounds() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    constexpr Rect kSecondDisplay{1920, 0, 800, 500};
    constexpr Rect kStaleAnchor{0, 0, 1920, 1080};
    if (!settings.init(cfg, kSecondDisplay, kStaleAnchor, false)) {
        CHECK(false);
        return;
    }
    SDL_Window* window = settings.window();
    CHECK(window != nullptr);
    if (!window) {
        settings.shutdown();
        return;
    }
    int w = 0;
    int h = 0;
    CHECK(SDL_GetWindowSize(window, &w, &h));
    // 800x500 minus 16 px margins on both sides.
    CHECK(w <= 768);
    CHECK(h <= 468);
    int x = 0;
    int y = 0;
    if (SDL_GetWindowPosition(window, &x, &y)) {
        CHECK(x >= kSecondDisplay.x);
        CHECK(x + w <= kSecondDisplay.x + kSecondDisplay.w);
        CHECK(y >= kSecondDisplay.y);
        CHECK(y + h <= kSecondDisplay.y + kSecondDisplay.h);
    }
    settings.shutdown();
}

// Plain Wayland rejects SDL_SetWindowPosition for ordinary toplevels. With
// native placement disabled the host window must never be moved to the
// anchor's computed position; other platforms keep centring.
void testCreateHostSkipsPositionWithoutNativePlacement() {
    constexpr Rect kSecondDisplay{1920, 0, 800, 500};
    SettingsWindow settings;
    settings.setNativePlacementSupported(false);
    const Config cfg = defaultConfig();
    if (!settings.init(cfg, kSecondDisplay, kSecondDisplay, false)) {
        CHECK(false);
        return;
    }
    SDL_Window* window = settings.window();
    CHECK(window != nullptr);
    if (window) {
        int w = 0;
        int h = 0;
        CHECK(SDL_GetWindowSize(window, &w, &h));
        const int centredX = kSecondDisplay.x + (kSecondDisplay.w - w) / 2;
        int x = 0;
        int y = 0;
        if (SDL_GetWindowPosition(window, &x, &y)) {
            // The skipped call leaves SDL's default placement instead of the
            // anchor's display.
            CHECK(x < kSecondDisplay.x);
            CHECK(x != centredX);
        }
    }
    settings.shutdown();
}

void testCreateHostPositionsWithNativePlacement() {
    constexpr Rect kSecondDisplay{1920, 0, 800, 500};
    SettingsWindow settings;
    settings.setNativePlacementSupported(true);
    const Config cfg = defaultConfig();
    if (!settings.init(cfg, kSecondDisplay, kSecondDisplay, false)) {
        CHECK(false);
        return;
    }
    SDL_Window* window = settings.window();
    CHECK(window != nullptr);
    if (window) {
        int w = 0;
        int h = 0;
        CHECK(SDL_GetWindowSize(window, &w, &h));
        const int expectedX = kSecondDisplay.x + (kSecondDisplay.w - w) / 2;
        const int expectedY = kSecondDisplay.y + (kSecondDisplay.h - h) / 2;
        int x = 0;
        int y = 0;
        CHECK(SDL_GetWindowPosition(window, &x, &y));
        CHECK(x == expectedX);
        CHECK(y == expectedY);
    }
    settings.shutdown();
}

void testUiFontReload() {
    SettingsWindow settings;
    Config cfg = defaultConfig();
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);

    Harness h(settings);
    h.frame();

    // Rebuilding the atlas with a new size must be safe between frames; the
    // next frame lays out with the derived small/title sizes.
    cfg.uiFont.px = 20;
    settings.reloadFonts(cfg.uiFont);
    h.frame();
    h.frame();

    // A missing path falls back to the platform UI face instead of failing.
    cfg.uiFont.path = "/tmp/popterm-no-such-ui-font.ttf";
    settings.reloadFonts(cfg.uiFont);
    h.frame();
    h.frame();

    // Unchanged font config is a no-op (and must not invalidate pointers).
    cfg.uiFont = defaultConfig().uiFont;
    settings.reloadFonts(cfg.uiFont);
    h.frame();
    settings.reloadFonts(cfg.uiFont);
    h.frame();

    settings.shutdown();
}

struct TempDir {
    std::string path;

    TempDir() {
        char tmpl[] = "/tmp/popterm-settings-XXXXXX";
        if (char* dir = ::mkdtemp(tmpl)) path = dir;
    }
    ~TempDir() {
        if (!path.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

bool writeFile(const std::string& path, std::string_view data) {
    std::ofstream out(path, std::ios::binary);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

#if defined(__linux__)
bool procMapsContain(std::string_view needle) {
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line)) {
        if (line.find(needle) != std::string::npos) return true;
    }
    return false;
}
#endif

std::string systemUiFontForTest() {
    const std::vector<SystemFontFace> faces = resolveSystemSansFonts();
    for (const SystemFontFace& face : faces) {
        if (std::filesystem::is_regular_file(face.path)) return face.path;
    }
    return {};
}

void testFontMappingsLifetime() {
    TempDir dir;
    CHECK(!dir.path.empty());
    if (dir.path.empty()) return;
    const std::filesystem::path font = std::filesystem::path(dir.path) / "a.ttf";
    CHECK(writeFile(font.string(), "mapped button font bytes"));

    FontMappings mappings;
    auto first = mappings.map(font.string());
    CHECK(first.has_value());
    if (first) {
        CHECK((*first)->size() == 24);
        CHECK(mappings.size() == 1);
#if defined(__linux__)
        CHECK(procMapsContain(font.string()));
#endif
    }

    // The same path reuses one mapping; failures are not cached.
    auto again = mappings.map(font.string());
    CHECK(again.has_value());
    if (first && again) CHECK(*first == *again);
    auto missing = mappings.map((std::filesystem::path(dir.path) / "missing.ttf")
                                    .string());
    CHECK(!missing.has_value());
    CHECK(mappings.size() == 1);

    mappings.clear();
    CHECK(mappings.empty());
#if defined(__linux__)
    CHECK(!procMapsContain(font.string()));
#endif
}

// The font files mapped for the ImGui atlas stay mapped for as long as that
// context lives, are replaced on reloadFonts(), and are released by shutdown.
void testSettingsFontMappings() {
    const std::string source = systemUiFontForTest();
    if (source.empty()) {
        std::printf("skip: no system UI font for mapping lifecycle test\n");
        return;
    }
    TempDir dir;
    CHECK(!dir.path.empty());
    if (dir.path.empty()) return;
    const std::filesystem::path fontA =
        std::filesystem::path(dir.path) / "popterm-ui-a.ttf";
    const std::filesystem::path fontB =
        std::filesystem::path(dir.path) / "popterm-ui-b.ttf";
    std::error_code ec;
    std::filesystem::copy_file(source, fontA,
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    CHECK(!ec);
    std::filesystem::copy_file(source, fontB,
                               std::filesystem::copy_options::overwrite_existing,
                               ec);
    CHECK(!ec);
    if (ec) return;

    SettingsWindow settings;
    Config cfg = defaultConfig();
    cfg.uiFont.path = fontA.string();
    constexpr Rect kScreen{0, 0, 1536, 960};
    if (!settings.init(cfg, kScreen, kScreen, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);
    {
        Harness h(settings);
        h.frame();
#if defined(__linux__)
        CHECK(procMapsContain(fontA.string()));
        CHECK(!procMapsContain(fontB.string()));
#endif
    }

    cfg.uiFont.path = fontB.string();
    settings.reloadFonts(cfg.uiFont);
    {
        Harness h(settings);
        h.frame();
#if defined(__linux__)
        CHECK(!procMapsContain(fontA.string()));
        CHECK(procMapsContain(fontB.string()));
#endif
    }

    settings.shutdown();
#if defined(__linux__)
    CHECK(!procMapsContain(fontA.string()));
    CHECK(!procMapsContain(fontB.string()));
#endif

    // A repeated open reuses the same SettingsWindow and builds fresh
    // mappings for the still-configured face.
    if (!settings.init(cfg, kScreen, kScreen, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);
    {
        Harness h(settings);
        h.frame();
#if defined(__linux__)
        CHECK(procMapsContain(fontB.string()));
#endif
    }
    settings.shutdown();
#if defined(__linux__)
    CHECK(!procMapsContain(fontB.string()));
#endif
}

void testBilingualUi() {
    SettingsWindow settings;
    Config cfg = defaultConfig();
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);
    Harness h(settings);
    h.draft().language = "zh";
    h.frame();
    SDL_Window* window = settings.window();
    CHECK(window != nullptr);
    if (window) {
        const char* title = SDL_GetWindowTitle(window);
        CHECK(title != nullptr);
        if (title) CHECK(std::string_view(title) == "popterm 设置");
    }
    h.draft().language = "en";
    h.frame();
    if (window) {
        const char* title = SDL_GetWindowTitle(window);
        CHECK(title != nullptr);
        if (title) CHECK(std::string_view(title) == "popterm Settings");
    }
    settings.shutdown();
}

bool hasText(const std::string& haystack, std::string_view needle) {
    return haystack.find(needle) != std::string::npos;
}

// Pure capability gating: every row has a bilingual reason when disabled and
// default capabilities keep every row enabled.
void testCapabilityGating() {
    auto keyOf = [](const char* name) -> const ConfigKey* {
        const ConfigKey* key = findConfigKey(name);
        CHECK(key != nullptr);
        return key;
    };
    const ConfigKey* placement = keyOf("window.placement");
    const ConfigKey* width = keyOf("window.width");
    const ConfigKey* height = keyOf("window.height");
    const ConfigKey* alwaysOnTop = keyOf("window.always_on_top");
    const ConfigKey* shadow = keyOf("window.shadow");
    const ConfigKey* corner = keyOf("window.corner_radius");
    const ConfigKey* opacity = keyOf("window.opacity");
    const ConfigKey* notifications = keyOf("term.notifications");
    const ConfigKey* bell = keyOf("term.bell");
    const ConfigKey* tabsShow = keyOf("tabs.show");
    if (!placement || !width || !height || !alwaysOnTop || !shadow ||
        !corner || !opacity || !notifications || !bell || !tabsShow) {
        return;
    }

    const SettingsCapabilities desktop;
    for (const ConfigKey& key : configKeys()) {
        CHECK(settingsRowGate(key, desktop).enabled);
    }
    // Width/height are always next-launch rows; their explanation is static.
    CHECK(hasText(settingsRowGate(*width, desktop).tooltipEn, "process startup"));
    CHECK(hasText(settingsRowGate(*height, desktop).tooltipZh, "下次启动"));

    // Plain Wayland: always-on-top is disabled, placement stays editable but
    // explains that only the slide direction remains; margin is not a row.
    SettingsCapabilities wayland = desktop;
    wayland.nativePlacement = false;
    wayland.alwaysOnTop = false;
    const SettingsRowGate placementGate = settingsRowGate(*placement, wayland);
    CHECK(placementGate.enabled);
    CHECK(hasText(placementGate.tooltipEn, "Wayland"));
    CHECK(hasText(placementGate.tooltipEn, "slide"));
    CHECK(hasText(placementGate.tooltipZh, "合成器"));
    CHECK(hasText(placementGate.tooltipZh, "滑入"));
    const SettingsRowGate topGate = settingsRowGate(*alwaysOnTop, wayland);
    CHECK(!topGate.enabled);
    CHECK(hasText(topGate.tooltipEn, "xdg-shell"));
    CHECK(hasText(topGate.tooltipZh, "纯 Wayland"));
    const ConfigKey* margin = keyOf("window.margin");
    CHECK(margin != nullptr);
    if (margin) CHECK(margin->widget == SettingsWidget::None);
    for (const ConfigKey* row : settingsKeys(SettingsTab::Window)) {
        CHECK(configKeyName(*row) != "window.margin");
    }

    // Linux has no native window chrome: shadow is disabled, while
    // opacity/corner stay available through the renderer blend pass.
    SettingsCapabilities linux = desktop;
    linux.windowChrome = false;
    const SettingsRowGate shadowGate = settingsRowGate(*shadow, linux);
    CHECK(!shadowGate.enabled);
    CHECK(hasText(shadowGate.tooltipEn, "macOS"));
    CHECK(hasText(shadowGate.tooltipEn, "Linux"));
    CHECK(hasText(shadowGate.tooltipZh, "macOS"));
    CHECK(hasText(shadowGate.tooltipZh, "Linux"));
    CHECK(settingsRowGate(*opacity, linux).enabled);
    CHECK(settingsRowGate(*corner, linux).enabled);

    // Software renderer without compositor alpha: both opacity and rounded
    // corners cannot take effect and are disabled with a reason.
    SettingsCapabilities software = linux;
    software.windowAlpha = false;
    software.rendererWindowEffects = false;
    const SettingsRowGate opacityGate = settingsRowGate(*opacity, software);
    CHECK(!opacityGate.enabled);
    CHECK(hasText(opacityGate.tooltipEn, "per-window alpha"));
    CHECK(hasText(opacityGate.tooltipEn, "custom blend"));
    CHECK(hasText(opacityGate.tooltipZh, "合成器"));
    CHECK(hasText(opacityGate.tooltipZh, "混合模式"));
    const SettingsRowGate cornerGate = settingsRowGate(*corner, software);
    CHECK(!cornerGate.enabled);
    CHECK(hasText(cornerGate.tooltipEn, "software renderer"));
    CHECK(hasText(cornerGate.tooltipZh, "软件"));
    CHECK(!settingsRowGate(*shadow, software).enabled);

    // Notifications and bell stay editable when their backends are missing,
    // and their tooltips state the in-app fallback in both languages.
    SettingsCapabilities noAlerts = desktop;
    noAlerts.notifications = false;
    noAlerts.audibleBell = false;
    const SettingsRowGate notifyGate =
        settingsRowGate(*notifications, noAlerts);
    CHECK(notifyGate.enabled);
    CHECK(hasText(notifyGate.tooltipEn, "No notification backend"));
    CHECK(hasText(notifyGate.tooltipEn, "attention border"));
    CHECK(hasText(notifyGate.tooltipZh, "没有通知后端"));
    CHECK(hasText(notifyGate.tooltipZh, "提醒边框"));
    const SettingsRowGate bellGate = settingsRowGate(*bell, noAlerts);
    CHECK(bellGate.enabled);
    CHECK(hasText(bellGate.tooltipEn, "No audible bell path"));
    CHECK(hasText(bellGate.tooltipEn, "attention border"));
    CHECK(hasText(bellGate.tooltipZh, "声音路径"));
    CHECK(hasText(bellGate.tooltipZh, "提醒边框"));

    // Disabling the tab bar removes the drag handle and settings gear; the
    // tooltip names the remaining ways into settings in both languages.
    const SettingsRowGate tabsGate = settingsRowGate(*tabsShow, desktop);
    CHECK(tabsGate.enabled);
    CHECK(hasText(tabsGate.tooltipEn, "gear"));
    CHECK(hasText(tabsGate.tooltipEn, "drag handle"));
    CHECK(hasText(tabsGate.tooltipEn, "popterm --settings"));
    CHECK(hasText(tabsGate.tooltipZh, "齿轮"));
    CHECK(hasText(tabsGate.tooltipZh, "拖动手柄"));
    CHECK(hasText(tabsGate.tooltipZh, "popterm --settings"));
}

// Setting the full capability set before init must be safe and the panel
// still renders with the most restrictive combination.
void testCapabilitiesBeforeInit() {
    SettingsWindow settings;
    SettingsCapabilities caps;
    caps.alwaysOnTop = false;
    caps.nativePlacement = false;
    caps.windowChrome = false;
    caps.windowAlpha = false;
    caps.rendererWindowEffects = false;
    caps.notifications = false;
    caps.audibleBell = false;
    settings.setCapabilities(caps);

    const Config cfg = defaultConfig();
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);
    Harness h(settings);
    h.frame();
    h.frame();
    settings.shutdown();
}

// /proc/self/status VmRSS in KiB, or -1 where unavailable.
long residentKiB() {
#if defined(__linux__)
    std::ifstream status("/proc/self/status");
    std::string key;
    long value = -1;
    std::string unit;
    while (status >> key) {
        if (key == "VmRSS:") {
            status >> value >> unit;
            return value;
        }
        std::string rest;
        std::getline(status, rest);
    }
#endif
    return -1;
}

// Repeated open/close cycles must rebuild a clean panel and leave memory
// stable: the CJK font atlas and the panel's transient containers are released
// by shutdown(), not accumulated across sessions.
void testRepeatedOpenCloseStable() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    const bool measure =
        residentKiB() > 0
#if defined(__SANITIZE_ADDRESS__)
        && false
#endif
        ;
    long firstCycleKiB = -1;
    for (int cycle = 0; cycle < 5; ++cycle) {
        if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                           Rect{0, 0, 1536, 960}, false)) {
            CHECK(false);
            return;
        }
        CHECK(settings.ready());
        CHECK(settings.window() != nullptr);
        settings.open(cfg);
        settings.setStatus(std::string(4096, 'x'));
        Harness h(settings);
        h.frame();
        h.frame();
        settings.shutdown();
        CHECK(!settings.ready());
        CHECK(settings.window() == nullptr);
        // Shutdown is idempotent and must stay safe between cycles.
        settings.shutdown();
        releaseHeapPages();
        if (measure) {
            const long rss = residentKiB();
            if (cycle == 0) {
                firstCycleKiB = rss;
            } else {
                CHECK(rss <= firstCycleKiB + 8192);
            }
        }
    }
    // The panel still opens and renders after all cycles.
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);
    Harness finalHarness(settings);
    finalHarness.frame();
    CHECK(settings.ready());
    settings.shutdown();
}


// The curated glyph set follows the schema/panel copy instead of a generic
// simplified-Chinese table, and still covers every character it contains.
void testGlyphRangeSource() {
    const std::string& text = settingsUiGlyphText();
    CHECK(!text.empty());
    const std::vector<std::uint32_t>& codepoints =
        settingsUiGlyphCodepoints();
    CHECK(codepoints.size() > 300);
    // The generic common-Chinese table is 2500 ideographs; this set only
    // contains the panel's copy.
    CHECK(codepoints.size() < 1200);
    for (const std::uint32_t cp : {0x20u, 0x41u, 0x7Eu}) {
        CHECK(settingsUiGlyphInRange(cp));
    }
    int missing = 0;
    for (const std::uint32_t cp : decodeUtf8(text)) {
        if (isWhitespace(cp)) continue;
        if (!settingsUiGlyphInRange(cp)) {
            if (missing < 5) {
                std::fprintf(stderr, "glyph range misses U+%04X\n",
                             static_cast<unsigned>(cp));
            }
            ++missing;
        }
    }
    CHECK(missing == 0);

    // Every schema label, tooltip and enum choice is part of the source set.
    for (const ConfigKey& key : configKeys()) {
        for (const char* item :
             {key.labelEn, key.labelZh, key.tooltipEn, key.tooltipZh}) {
            if (!item) continue;
            for (const std::uint32_t cp : decodeUtf8(item)) {
                if (!isWhitespace(cp)) CHECK(settingsUiGlyphInRange(cp));
            }
        }
        for (int i = 0; i < key.enumCount; ++i) {
            for (const char* item : {key.enumValues[i].labelEn,
                                     key.enumValues[i].labelZh}) {
                if (!item) continue;
                for (const std::uint32_t cp : decodeUtf8(item)) {
                    if (!isWhitespace(cp)) CHECK(settingsUiGlyphInRange(cp));
                }
            }
        }
    }

    // Validation and status messages the panel can show are covered too.
    Config bad = defaultConfig();
    bad.font.path = "/tmp/popterm-missing-font.ttf";
    for (bool chinese : {false, true}) {
        for (const std::uint32_t cp : decodeUtf8(
                 validateSettings(bad, chinese))) {
            if (!isWhitespace(cp)) CHECK(settingsUiGlyphInRange(cp));
        }
    }
    bad = defaultConfig();
    bad.uiFont.path = "/tmp/popterm-missing-ui-font.ttf";
    for (bool chinese : {false, true}) {
        for (const std::uint32_t cp : decodeUtf8(
                 validateSettings(bad, chinese))) {
            if (!isWhitespace(cp)) CHECK(settingsUiGlyphInRange(cp));
        }
    }
    bad = defaultConfig();
    bad.themeName = "no-such-preset";
    for (bool chinese : {false, true}) {
        for (const std::uint32_t cp : decodeUtf8(
                 validateSettings(bad, chinese))) {
            if (!isWhitespace(cp)) CHECK(settingsUiGlyphInRange(cp));
        }
    }
    bad = defaultConfig();
    bad.updateUrl = "http://example.invalid/update.json";
    for (bool chinese : {false, true}) {
        const std::string message = validateSettings(bad, chinese);
        CHECK(!message.empty());
        for (const std::uint32_t cp : decodeUtf8(message)) {
            if (!isWhitespace(cp)) CHECK(settingsUiGlyphInRange(cp));
        }
    }

    // A character outside the panel copy (also outside the common set is not
    // required) is deliberately not preloaded.
    std::uint32_t outside = 0;
    for (std::uint32_t cp = 0x4E00; cp <= 0x9FFF; ++cp) {
        if (!settingsUiGlyphInRange(cp)) {
            outside = cp;
            break;
        }
    }
    CHECK(outside != 0);
}

// The atlas covers every panel/schema string in both languages without tofu,
// stays smaller than the generic CJK table, and still resolves arbitrary
// Chinese typed by the user on demand.
void testGlyphCoverageAndUserText() {
    SettingsWindow settings;
    Config cfg = defaultConfig();
    if (!settings.init(cfg, Rect{0, 0, 1536, 960},
                       Rect{0, 0, 1536, 960}, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);
    Harness h(settings);
    h.frame();
    CHECK(uiAtlasTextureWidth() > 0);
    CHECK(uiAtlasTextureHeight() > 0);
    CHECK(uiLoadedGlyphCount() > 0);
    CHECK(uiLoadedGlyphCount() < 1200);

    int missing = 0;
    for (const std::uint32_t cp : decodeUtf8(settingsUiGlyphText())) {
        if (isWhitespace(cp)) continue;
        if (!uiFontRendersGlyph(cp)) {
            if (missing < 10) {
                std::fprintf(stderr, "no glyph for U+%04X\n",
                             static_cast<unsigned>(cp));
            }
            ++missing;
        }
    }
    CHECK(missing == 0);
    CHECK(uiLoadedGlyphCount() < 1200);
    std::printf("glyph set: %zu codepoints, atlas %zux%zu, loaded %zu\n",
                settingsUiGlyphCodepoints().size(), uiAtlasTextureWidth(),
                uiAtlasTextureHeight(), uiLoadedGlyphCount());

    // Arbitrary Chinese text that is not in the curated set still renders
    // through the merged CJK fallback face on demand; typing it into the
    // search field exercises the real text-input path.
    std::uint32_t outside = 0;
    std::uint32_t outside2 = 0;
    for (std::uint32_t cp = 0x9F00; cp <= 0x9FFF; ++cp) {
        if (settingsUiGlyphInRange(cp)) continue;
        if (outside == 0) {
            outside = cp;
        } else {
            outside2 = cp;
            break;
        }
    }
    CHECK(outside != 0);
    CHECK(outside2 != 0);
    if (outside != 0 && outside2 != 0) {
        const std::size_t before = uiLoadedGlyphCount();
        h.motion(100.0f, 83.0f);
        h.button(100.0f, 83.0f, true);
        h.button(100.0f, 83.0f, false);
        const std::string typed = encodeUtf8(outside);
        h.textInput(typed.c_str());
        CHECK(uiLoadedGlyphCount() > before);
        CHECK(uiFontRendersGlyph(outside));

        // Font-path-like status text shown in the footer uses the same
        // on-demand path for user-entered Chinese.
        settings.setStatus("找不到字体文件：/tmp/" + encodeUtf8(outside2) +
                           ".ttf");
        h.frame();
        h.frame();
        CHECK(uiFontRendersGlyph(outside2));
    }

    settings.shutdown();
    CHECK(!uiFontRendersGlyph(0x41));
}

// Switching languages, rebuilding the atlas for a new size/path and reopening
// the panel after shutdown keep both languages covered.
void testGlyphSwitchReloadAndReopen() {
    SettingsWindow settings;
    Config cfg = defaultConfig();
    constexpr Rect kScreen{0, 0, 1536, 960};
    if (!settings.init(cfg, kScreen, kScreen, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);
    Harness h(settings);
    h.draft().language = "zh";
    h.frame();
    CHECK(uiFontRendersGlyph(0x8BBE));  // 设
    CHECK(uiFontRendersGlyph(0x7F6E));  // 置
    CHECK(uiLoadedGlyphCount() < 1200);

    h.draft().language = "en";
    h.frame();
    CHECK(uiFontRendersGlyph('S'));
    CHECK(uiFontRendersGlyph('g'));
    CHECK(uiFontRendersGlyph(0x8BBE));

    // Reload with a new size rebuilds the fonts and still resolves both
    // languages.
    cfg.uiFont.px = 20;
    settings.reloadFonts(cfg.uiFont);
    h.draft().language = "zh";
    h.frame();
    h.frame();
    CHECK(uiFontRendersGlyph(0x8BBE));
    h.draft().language = "en";
    h.frame();
    CHECK(uiFontRendersGlyph('A'));

    // A missing path falls back to the platform UI face plus CJK fallback.
    cfg.uiFont.path = "/tmp/popterm-no-such-ui-font.ttf";
    settings.reloadFonts(cfg.uiFont);
    h.draft().language = "zh";
    h.frame();
    CHECK(uiFontRendersGlyph(0x8BBE));
    CHECK(uiFontRendersGlyph(0x9F98));

    // Close, reopen and check fresh mappings and fresh atlas coverage.
    settings.shutdown();
    CHECK(!uiFontRendersGlyph(0x8BBE));
    cfg.uiFont = defaultConfig().uiFont;
    if (!settings.init(cfg, kScreen, kScreen, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg);
    Harness h2(settings);
    h2.draft().language = "en";
    h2.frame();
    CHECK(uiAtlasTextureWidth() > 0);
    CHECK(uiFontRendersGlyph('A'));
    h2.draft().language = "zh";
    h2.frame();
    CHECK(uiFontRendersGlyph(0x8BBE));
    CHECK(uiFontRendersGlyph(0x9F98));
    settings.shutdown();
}

void testUpdatePanelStates() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    constexpr Rect kScreen{0, 0, 1536, 960};
    if (!settings.init(cfg, kScreen, kScreen, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg, SettingsTab::Update);
    Harness h(settings);
    auto render = [&](const UpdateUiState& state, const char* language) {
        settings.setUpdateState(state);
        h.draft().language = language;
        const SettingsWindow::FrameResult result =
            settings.frame(&h.draft(), "");
        CHECK(result.updateAction == UpdateAction::None);
        h.frame();
    };

    UpdateUiState state;
    state.currentVersion = "0.0.2";
    render(state, "en");
    render(state, "zh");

    state.checking = true;
    render(state, "en");
    state.checking = false;

    state.hasLastChecked = true;
    state.lastCheckedMs = 1766620800000LL;
    state.latestVersion = "0.0.2";
    state.phase = UpdatePhase::UpToDate;
    render(state, "en");
    render(state, "zh");

    state.phase = UpdatePhase::Available;
    state.latestVersion = "0.0.3";
    state.pageUrl = "https://example.invalid/releases/tag/v0.0.3";
    state.notes = "## Changes\n- fixed a bug\n- improved speed";
    state.installUi = UpdateInstallUi::Blocked;
    state.installBlockedReason = kUpdateReasonNeedDeb;
    render(state, "en");
    render(state, "zh");

    state.installUi = UpdateInstallUi::Available;
    render(state, "en");
    render(state, "zh");

    // A failed manual check keeps the available update visible alongside the
    // error, plus the release-page failure line.
    state.error = {"connection refused", "连接被拒绝"};
    state.pageOpenFailed = true;
    render(state, "en");
    render(state, "zh");
    state.error = {};
    state.pageOpenFailed = false;

    state.phase = UpdatePhase::Downloading;
    state.downloadReceived = 512;
    state.downloadTotal = 1024;
    render(state, "en");
    render(state, "zh");

    state.phase = UpdatePhase::Verifying;
    render(state, "en");
    state.phase = UpdatePhase::Installing;
    render(state, "zh");

    state.phase = UpdatePhase::InstallFailed;
    state.error = {"apt-get exited with status 100",
                   "apt-get 退出状态为 100"};
    state.installCommand = "sudo apt install /tmp/popterm.deb";
    render(state, "en");
    render(state, "zh");

    state.phase = UpdatePhase::CheckFailed;
    state.error = {"connection refused", "connection refused"};
    render(state, "en");
    render(state, "zh");

    settings.shutdown();
}

void testShellIntegrationPanelStates() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    constexpr Rect kScreen{0, 0, 1536, 960};
    if (!settings.init(cfg, kScreen, kScreen, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg, SettingsTab::Terminal);
    Harness h(settings);
    auto render = [&](const ShellIntegrationState& state,
                      const char* language) {
        settings.setShellIntegrationState(state);
        h.draft().language = language;
        const SettingsWindow::FrameResult result =
            settings.frame(&h.draft(), "");
        CHECK(result.shellIntegrationAction == ShellIntegrationAction::None);
        h.frame();
    };

    ShellIntegrationState state;
    state.shell = "/usr/bin/zsh";
    state.shellName = "zsh";
    state.supported = true;
    state.rcPath = "/home/user/.zshrc";
    state.scriptPath = "/home/user/.config/popterm/shell-integration/"
                       "popterm-integration.zsh";
    render(state, "en");
    render(state, "zh");

    state.installed = true;
    render(state, "en");
    render(state, "zh");

    state.error = "cannot write /home/user/.zshrc: Permission denied";
    render(state, "en");
    render(state, "zh");
    state.error.clear();

    // Environment blockers render their own explanation instead of the
    // unsupported-shell or install-failed copy.
    for (const ShellIntegrationBlocker blocker :
         {ShellIntegrationBlocker::MissingHome,
          ShellIntegrationBlocker::RelativeZdotdir,
          ShellIntegrationBlocker::MissingConfigDir}) {
        state.blocker = blocker;
        state.rcPath.clear();
        state.error.clear();
        render(state, "en");
        render(state, "zh");
    }

    // Unsupported shells still render the detected name and the explanation.
    state = ShellIntegrationState{};
    state.shell = "/bin/sh";
    state.shellName = "sh";
    state.blocker = ShellIntegrationBlocker::UnsupportedShell;
    render(state, "en");
    render(state, "zh");

    // Long paths are ellipsized instead of overflowing the card.
    state.shell = "/very/long/path/to/some/where/fish";
    state.shellName = "fish";
    state.supported = true;
    state.installed = true;
    state.rcPath = "/home/user/" + std::string(240, 'x') +
                   "/.config/fish/config.fish";
    state.scriptPath = "/home/user/.config/popterm/shell-integration/"
                       "popterm-integration.fish";
    render(state, "en");

    settings.shutdown();
}

void testShellIntegrationPanelAction() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    constexpr Rect kScreen{0, 0, 1536, 960};
    if (!settings.init(cfg, kScreen, kScreen, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg, SettingsTab::Terminal);
    Harness h(settings);
    h.draft().language = "en";
    SDL_Window* window = settings.window();
    CHECK(window != nullptr);
    if (!window) {
        settings.shutdown();
        return;
    }
    const Uint32 windowId = SDL_GetWindowID(window);
    auto frame = [&]() { return settings.frame(&h.draft(), ""); };
    auto clickAt = [&](float x, float y) -> ShellIntegrationAction {
        ShellIntegrationAction found = ShellIntegrationAction::None;
        auto runFrame = [&]() {
            const SettingsWindow::FrameResult result = frame();
            if (result.shellIntegrationAction != ShellIntegrationAction::None) {
                found = result.shellIntegrationAction;
            }
        };
        SDL_Event motion{};
        motion.type = SDL_EVENT_MOUSE_MOTION;
        motion.motion.windowID = windowId;
        motion.motion.x = x;
        motion.motion.y = y;
        settings.processEvent(motion);
        runFrame();
        runFrame();

        SDL_Event down{};
        down.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        down.button.windowID = windowId;
        down.button.button = SDL_BUTTON_LEFT;
        down.button.down = true;
        down.button.clicks = 1;
        down.button.x = x;
        down.button.y = y;
        settings.processEvent(down);
        runFrame();
        runFrame();

        SDL_Event up{};
        up.type = SDL_EVENT_MOUSE_BUTTON_UP;
        up.button.windowID = windowId;
        up.button.button = SDL_BUTTON_LEFT;
        up.button.down = false;
        up.button.clicks = 1;
        up.button.x = x;
        up.button.y = y;
        settings.processEvent(up);
        runFrame();
        runFrame();
        return found;
    };

    ShellIntegrationState state;
    state.shell = "/usr/bin/zsh";
    state.shellName = "zsh";
    state.supported = true;
    state.rcPath = "/home/user/.zshrc";
    state.scriptPath = "/home/user/.config/popterm/shell-integration/"
                       "popterm-integration.zsh";
    settings.setShellIntegrationState(state);
    frame();
    frame();

    // The card sits at the top of the Terminal page; scan a small vertical
    // range so font-metric differences across platforms cannot move the click
    // off the 32 px button (the rest of the card is non-interactive).
    ShellIntegrationAction action = ShellIntegrationAction::None;
    for (float y = 210.0f; y <= 290.0f && action == ShellIntegrationAction::None;
         y += 8.0f) {
        action = clickAt(320.0f, y);
    }
    CHECK(action == ShellIntegrationAction::Install);

    // An environment blocker removes the button entirely.
    state.blocker = ShellIntegrationBlocker::MissingHome;
    state.rcPath.clear();
    state.error.clear();
    settings.setShellIntegrationState(state);
    frame();
    frame();
    action = ShellIntegrationAction::None;
    for (float y = 210.0f; y <= 290.0f && action == ShellIntegrationAction::None;
         y += 8.0f) {
        action = clickAt(320.0f, y);
    }
    CHECK(action == ShellIntegrationAction::None);

    settings.shutdown();
}

void testUpdatePanelActions() {
    SettingsWindow settings;
    const Config cfg = defaultConfig();
    constexpr Rect kScreen{0, 0, 1536, 960};
    if (!settings.init(cfg, kScreen, kScreen, false)) {
        CHECK(false);
        return;
    }
    settings.open(cfg, SettingsTab::Update);
    Harness h(settings);
    h.draft().language = "en";
    SDL_Window* window = settings.window();
    CHECK(window != nullptr);
    if (!window) {
        settings.shutdown();
        return;
    }
    const Uint32 windowId = SDL_GetWindowID(window);
    auto frame = [&]() {
        return settings.frame(&h.draft(), "");
    };
    auto clickAt = [&](float x, float y) -> UpdateAction {
        UpdateAction found = UpdateAction::None;
        auto runFrame = [&]() {
            const SettingsWindow::FrameResult result = frame();
            if (result.updateAction != UpdateAction::None) {
                found = result.updateAction;
            }
        };
        SDL_Event motion{};
        motion.type = SDL_EVENT_MOUSE_MOTION;
        motion.motion.windowID = windowId;
        motion.motion.x = x;
        motion.motion.y = y;
        settings.processEvent(motion);
        runFrame();
        runFrame();

        SDL_Event down{};
        down.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
        down.button.windowID = windowId;
        down.button.button = SDL_BUTTON_LEFT;
        down.button.down = true;
        down.button.clicks = 1;
        down.button.x = x;
        down.button.y = y;
        settings.processEvent(down);
        runFrame();
        runFrame();

        SDL_Event up{};
        up.type = SDL_EVENT_MOUSE_BUTTON_UP;
        up.button.windowID = windowId;
        up.button.button = SDL_BUTTON_LEFT;
        up.button.down = false;
        up.button.clicks = 1;
        up.button.x = x;
        up.button.y = y;
        settings.processEvent(up);
        runFrame();
        runFrame();
        return found;
    };

    UpdateUiState state;
    state.currentVersion = "0.0.2";
    state.phase = UpdatePhase::Available;
    state.latestVersion = "0.0.3";
    state.pageUrl = "https://example.invalid/releases/tag/v0.0.3";
    state.installUi = UpdateInstallUi::Hidden;
    settings.setUpdateState(state);
    frame();
    frame();
    CHECK(clickAt(300.0f, 227.0f) == UpdateAction::Check);
    CHECK(clickAt(450.0f, 227.0f) == UpdateAction::OpenPage);

    state.installUi = UpdateInstallUi::Available;
    settings.setUpdateState(state);
    frame();
    frame();
    CHECK(clickAt(650.0f, 227.0f) == UpdateAction::DownloadInstall);

    settings.shutdown();
}

}  // namespace

int main() {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::printf("skipped: SDL dummy video driver unavailable: %s\n",
                    SDL_GetError());
        return 77;
    }
    const char* driver = SDL_GetCurrentVideoDriver();
    if (!driver || std::string_view(driver) != "dummy") {
        std::printf("skipped: SDL dummy video driver not selected (got %s)\n",
                    driver ? driver : "none");
        SDL_Quit();
        return 77;
    }

    testThresholdAndDisabledMode();
    testCompositorMoveResetsImGuiMouse();
    testInitFollowsCurrentDisplayBounds();
    testCreateHostSkipsPositionWithoutNativePlacement();
    testCreateHostPositionsWithNativePlacement();
    testUiFontReload();
    testFontMappingsLifetime();
    testSettingsFontMappings();
    testBilingualUi();
    testCapabilityGating();
    testCapabilitiesBeforeInit();
    testRepeatedOpenCloseStable();
    testGlyphRangeSource();
    testGlyphCoverageAndUserText();
    testGlyphSwitchReloadAndReopen();
    testUpdatePanelStates();
    testShellIntegrationPanelStates();
    testShellIntegrationPanelAction();
    testUpdatePanelActions();
    SDL_Quit();

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return 1;
    }
    std::printf("all tests passed\n");
    return 0;
}
