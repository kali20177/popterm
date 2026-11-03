// Read-only view of a terminal screen.
//
// Phase 1 is backed by libvterm's VTermScreen; phase 2 will swap in the compact
// 16-byte-cell screen described in the design doc. The renderer must only ever
// depend on this interface, so the swap is a one-file change.
#pragma once

#include <string>

#include "core/Types.h"

namespace pt {

class ScreenView {
public:
    virtual ~ScreenView() = default;

    virtual int cols() const = 0;
    virtual int rows() const = 0;

    // Returns the displayed cell at (x, y). The scroll offset is already
    // applied: y == 0 is the top row of the current viewport, not necessarily
    // the live screen. Out-of-range returns a blank valid cell.
    virtual Cell cell(int x, int y) const = 0;

    virtual CursorState cursor() const = 0;

    // Scrollback viewport. scrollOffset() counts lines scrolled up from the
    // live screen; 0 means the live view. Implementations clamp to history.
    virtual int historyLines() const = 0;
    virtual int scrollOffset() const = 0;
    virtual void scrollUp(int lines) = 0;
    virtual void scrollDown(int lines) = 0;
    virtual void scrollToBottom() = 0;

    // True when displayed row y is a soft-wrap continuation of row y - 1.
    virtual bool rowWrapped(int y) const = 0;

    // Text in display coordinates, inclusive. Rows joined by a soft wrap are
    // concatenated without a newline; trailing blanks are trimmed per logical
    // line. Wide-cell right halves are skipped.
    virtual std::string toUtf8(int x0, int y0, int x1, int y1) const = 0;

    // Row-level damage. A row is dirty when its contents changed since the last
    // clearDamage(). Implementations may be conservative (whole row).
    virtual bool rowDirty(int y) const = 0;
    virtual bool anyDirty() const = 0;
    virtual void clearDamage() = 0;
    virtual void markAllDirty() = 0;

    // Monotonic counter incremented whenever the visible content changes; lets
    // the app decide whether a frame is needed at all.
    virtual uint64_t damageGeneration() const = 0;
};

}  // namespace pt
