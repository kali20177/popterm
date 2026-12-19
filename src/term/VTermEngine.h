// libvterm wrapper: parsing, screen state, input encoding.
//
// Phase 1 uses libvterm's own VTermScreen for maximum VT compatibility. The
// public surface is intentionally the same shape as the future compact screen,
// so the renderer never sees libvterm types.
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "core/Types.h"
#include "term/ScreenView.h"

namespace pt {

class VTermEngine final : public ScreenView {
public:
    using OutputFn = std::function<void(std::string_view)>;

    VTermEngine();
    ~VTermEngine() override;

    VTermEngine(const VTermEngine&) = delete;
    VTermEngine& operator=(const VTermEngine&) = delete;

    bool init(int cols, int rows, OutputFn output, std::string* err);
    void shutdown();

    // Total bytes the scrollback may retain; 0 disables history. Applies to
    // both existing and future lines.
    void setScrollbackLimit(size_t bytes);

    // Drops the scrollback and returns the viewport to the live screen, like
    // the shell sending CSI 3J: command marks anchored in history vanish with
    // their content, grid marks re-anchor onto the live rows. The whole grid is
    // marked dirty and the damage generation advances.
    void clearScrollback();

    // Drops spare capacity from shadow containers and temporary parser
    // buffers without discarding live screen, scrollback, marks, links or
    // graphics. Call while the application is hidden/idle; a later visible
    // frame may rebuild caches, so this never runs on the wake path.
    void releaseIdleMemory();

    // Cursor style used until the application sends DECSCUSR. shape is
    // 1 = block, 2 = underline, 3 = bar. Call before init() to seed the
    // initial state; calling it later applies immediately (config reload).
    void setCursorDefaults(int shape, bool blink);

    // OSC 52 clipboard access. The engine never touches SDL: the application
    // injects these hooks and they run synchronously on the feed path. Primary
    // maps to the X11/Wayland primary selection; the application decides how
    // to fall back when the platform has none (macOS uses the clipboard).
    enum class ClipboardTarget {
        Clipboard,
        Primary,
    };
    using ClipboardWriteFn =
        std::function<void(ClipboardTarget, std::string_view)>;
    using ClipboardReadFn = std::function<std::string(ClipboardTarget)>;

    // Both hooks may be empty: writes are then dropped with a debug log and
    // reads return an empty string. shutdown() clears them, so call this after
    // init(); the policy below survives re-initialisation.
    void setClipboardHooks(ClipboardWriteFn write, ClipboardReadFn read);

    // [term] osc52. Defaults to Write. A query is always answered so the
    // application never waits for a timeout; Off/Write answer with an empty
    // payload and ReadWrite answers with the current clipboard text (empty
    // when the hook is missing or the text exceeds the 1 MiB cap).
    void setOsc52Mode(Osc52Mode mode);

    // How Option/Alt combinations are encoded. The platform layer selects the
    // policy, so this module never has to know which OS it runs on.
    enum class OptionKeyMode {
        // Alt is a plain modifier: Alt+Left -> CSI 1;3D, Alt+B -> ESC b.
        Native,
        // macOS "Option is a typing key": Option+Left/Right -> ESC b / ESC f,
        // Option+printable emits nothing so SDL's TEXT_INPUT can deliver the
        // composed character (Option+B -> ∫). Special keys and Ctrl
        // combinations keep the Native encoding.
        MacCompose,
        // macOS "Option is Meta": Option+Left/Right -> ESC b / ESC f, the rest
        // matches Native (Option+B -> ESC b).
        MacMeta,
    };

    // Defaults to Native. Safe to call before init(); the setting survives
    // re-initialisation and applies to the next key event.
    void setOptionKeyMode(OptionKeyMode mode);

    void feed(std::string_view bytes);
    void resize(int cols, int rows);

    // SDL_Keycode + SDL_Keymod (SDL_KMOD_*).
    void keyEvent(uint32_t sdlKeycode, uint16_t sdlMod, bool pressed);
    void textInput(std::string_view utf8);
    void mouseMove(int col, int row, uint16_t sdlMod);
    void mouseButton(int sdlButton, bool pressed, uint16_t sdlMod);
    // Positive steps scroll up (away from the user), negative scroll down.
    void mouseWheel(int steps, uint16_t sdlMod);
    void focusEvent(bool focused);

    // Bracketed-paste aware paste.
    void sendPaste(std::string_view text);

    // Writes one legacy control byte to the application, bypassing the
    // keyboard protocols. Host actions that mean "send Ctrl+L" (clear screen)
    // need the traditional byte even when a program enabled kitty or
    // modifyOtherKeys; those protocols change user key encoding, not a host
    // command.
    void sendControlByte(uint8_t byte);

    // Cell metrics used to size kitty/sixel images in cells. The application
    // calls this after the renderer knows the font metrics; the defaults
    // (8x16) keep the engine usable before that.
    void setCellPixelSize(int width, int height);

    // Drops every decoded image and placement, releasing their memory and
    // budget share. Used when a tab is switched away or a session closes.
    void releaseGraphics();

    const TermModes& modes() const;

    // Window title set through OSC 0/2; empty until the application sets one.
    const std::string& title() const;

    // Absolute path reported by the shell through OSC 7 ("file://HOST/PATH"),
    // percent-decoded; empty until a valid report arrives. The alternate
    // screen does not clear it (a full-screen program must not forget where
    // the shell lives) and init()/shutdown() do.
    const std::string& workingDirectory() const;

    // Number of BELs received since the last call (visual bell / notification).
    int takeBellCount();

    // One desktop notification reported by the running program through OSC 9
    // ("9;MESSAGE") or OSC 777 ("777;notify;TITLE;BODY"). OSC 9 leaves the
    // title empty; both fields are valid UTF-8 and at most 4096 bytes (a
    // longer field is truncated on a codepoint boundary).
    struct Notification {
        std::string title;
        std::string body;
    };

    // Oldest queued notification, or nullopt when the queue is empty. The
    // queue holds at most 16 entries and drops the oldest when full, so a
    // program that spams the sequences cannot grow memory.
    std::optional<Notification> takeNotification();

    // Moves every queued notification out, oldest first. The application
    // drains this once per frame and applies its own rate limit.
    std::vector<Notification> drainNotifications();

    // ScreenView -------------------------------------------------------------
    int cols() const override;
    int rows() const override;
    Cell cell(int x, int y) const override;
    std::span<const uint32_t> cellCluster(int x, int y) const override;
    std::span<const Cell> row(int y) const override;
    std::span<const GraphicPlacement> graphics() const override;
    const GraphicImage* graphic(uint32_t id) const override;
    uint64_t graphicsEpoch() const override;
    CursorState cursor() const override;
    int historyLines() const override;
    int scrollOffset() const override;
    void scrollUp(int lines) override;
    void scrollDown(int lines) override;
    void scrollToBottom() override;
    void setScrollOffset(int offset) override;
    bool rowWrapped(int y) const override;
    bool rowWrappedAbsolute(int absoluteRow) const override;
    std::pair<int, int> logicalLineBounds(int absoluteRow) const override;
    std::string toUtf8(int x0, int y0, int x1, int y1) const override;
    std::string toUtf8Absolute(int x0, int row0, int x1, int row1) const override;
    uint64_t evictedLines() const override;
    std::vector<SearchMatch> search(std::string_view query) const override;
    void revealRow(int absoluteRow) override;
    std::span<const CommandMark> commandMarks() const override;
    std::string commandInputText(int anchorRow) const override;
    std::string commandOutputText(int anchorRow) const override;
    std::optional<HyperlinkSpan> hyperlinkAt(int x, int y) const override;
    bool rowDirty(int y) const override;
    bool anyDirty() const override;
    void clearDamage() override;
    void markAllDirty() override;
    uint64_t damageGeneration() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace pt
