// libvterm wrapper: parsing, screen state, input encoding.
//
// Phase 1 uses libvterm's own VTermScreen for maximum VT compatibility. The
// public surface is intentionally the same shape as the future compact screen,
// so the renderer never sees libvterm types.
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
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

    // Cursor style used until the application sends DECSCUSR. shape is
    // 1 = block, 2 = underline, 3 = bar. Call before init() to seed the
    // initial state; calling it later applies immediately (config reload).
    void setCursorDefaults(int shape, bool blink);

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

    // Cell metrics used to size kitty/sixel images in cells. The application
    // calls this after the renderer knows the font metrics; the defaults
    // (8x16) keep the engine usable before that.
    void setCellPixelSize(int width, int height);

    const TermModes& modes() const;

    // Window title set through OSC 0/2; empty until the application sets one.
    const std::string& title() const;

    // Number of BELs received since the last call (visual bell / notification).
    int takeBellCount();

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
    std::string toUtf8(int x0, int y0, int x1, int y1) const override;
    std::vector<SearchMatch> search(std::string_view query) const override;
    void revealRow(int absoluteRow) override;
    std::span<const CommandMark> commandMarks() const override;
    std::string commandInputText(int anchorRow) const override;
    std::string commandOutputText(int anchorRow) const override;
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
