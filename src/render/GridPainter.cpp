// Grid layers: background runs, selection, glyphs, preedit and cursor.
#include "render/GridPainter.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>

#include "core/Types.h"
#include "render/TextPainter.h"

namespace pt {

GridPainter::GridPainter(TextPainter& text, const Theme& theme)
    : text_(text), theme_(theme) {}

void GridPainter::paintBase(SDL_Renderer* renderer,
                            const FrameScene& scene) const {
    // RenderFillRect rather than a batch quad: this must cover every pixel
    // before any geometry is flushed, including the area outside the grid.
    const SDL_FColor base = toFColor(theme_.resolve(theme_.defaultBg));
    SDL_SetRenderDrawColorFloat(renderer, base.r, base.g, base.b, base.a);
    const SDL_FRect full{0.0f, 0.0f, static_cast<float>(scene.windowW),
                         static_cast<float>(scene.windowH)};
    SDL_RenderFillRect(renderer, &full);
}

void GridPainter::paint(QuadBatch& batch, const FrameScene& scene,
                        const GridGeometry& grid) const {
    const ScreenView& screen = *scene.screen;
    const int cw = text_.cellWidth();
    const int ch = text_.cellHeight();
    const float ascent = text_.ascent();
    const int cols = screen.cols();
    const int rows = screen.rows();
    const int padding = scene.padding;
    // Search highlights are sorted by display row; the cursor advances once per
    // row so painting stays O(rows + highlights), not O(rows * matches).
    size_t nextHighlight = 0;

    for (int y = 0; y < rows; ++y) {
        const float rowTop = static_cast<float>(grid.gridTop() + y * ch);

        // Prefer the backend's contiguous row view: it removes the per-cell
        // bounds check and the libvterm lookup from both passes below. The
        // span is ephemeral (see ScreenView::row), so consume it within this
        // iteration only; backends using the default row() return no cells and
        // fall back to cell() per column.
        const std::span<const Cell> rowSpan = screen.row(y);
        const bool haveRow =
            cols > 0 && rowSpan.size() == static_cast<size_t>(cols);
        const Cell* rowCells = haveRow ? rowSpan.data() : nullptr;

        // Background runs: one quad per run of equal, non-default bg.
        int runStart = -1;
        uint32_t runRgb = 0;
        for (int x = 0; x < cols; ++x) {
            const Cell cell = rowCells ? rowCells[x] : screen.cell(x, y);
            const Color bg = (cell.flags & kCellReverse) ? cell.fg : cell.bg;
            const uint32_t rgb = theme_.resolve(bg);
            const bool visible = !bg.isDefaultBg();

            if (visible && runStart >= 0 && rgb == runRgb) continue;
            if (runStart >= 0) {
                batch.addSolidQuad(static_cast<float>(padding + runStart * cw),
                                   rowTop,
                                   static_cast<float>(padding + x * cw),
                                   rowTop + static_cast<float>(ch),
                                   toFColor(runRgb));
                runStart = -1;
            }
            if (visible) {
                runStart = x;
                runRgb = rgb;
            }
        }
        if (runStart >= 0) {
            batch.addSolidQuad(static_cast<float>(padding + runStart * cw),
                               rowTop,
                               static_cast<float>(padding + cols * cw),
                               rowTop + static_cast<float>(ch),
                               toFColor(runRgb));
        }

        // Selection highlight sits between the background and the glyphs, so
        // text stays legible while the row is highlighted.
        if (scene.selection && !scene.selection->empty() &&
            y >= scene.selection->startY && y <= scene.selection->endY) {
            const int x0 = std::max(
                0, y == scene.selection->startY ? scene.selection->startX : 0);
            const int x1 =
                std::min(cols - 1, y == scene.selection->endY
                                       ? scene.selection->endX
                                       : cols - 1);
            if (x0 <= x1) {
                SDL_FColor sel = toFColor(theme_.resolve(theme_.selection));
                sel.a = 0.45f;
                batch.addSolidQuad(
                    static_cast<float>(padding + x0 * cw), rowTop,
                    static_cast<float>(padding + (x1 + 1) * cw),
                    rowTop + static_cast<float>(ch), sel);
            }
        }

        // Search matches sit above the selection (the active search result
        // must stay visible even over a selected range) and below the glyphs,
        // so text stays readable in both tints.
        while (nextHighlight < scene.searchHighlights.size() &&
               scene.searchHighlights[nextHighlight].row < y) {
            ++nextHighlight;
        }
        for (size_t i = nextHighlight;
             i < scene.searchHighlights.size() &&
             scene.searchHighlights[i].row == y;
             ++i) {
            const SearchHighlight& hl = scene.searchHighlights[i];
            const int x0 = std::clamp(hl.startCol, 0, cols - 1);
            const int x1 = std::clamp(hl.endCol, 0, cols - 1);
            if (x0 > x1) continue;
            SDL_FColor tint = toFColor(theme_.resolve(theme_.selection));
            tint.a = hl.current ? 0.62f : 0.30f;
            batch.addSolidQuad(static_cast<float>(padding + x0 * cw), rowTop,
                               static_cast<float>(padding + (x1 + 1) * cw),
                               rowTop + static_cast<float>(ch), tint);
        }

        // Hovered URL: a subtle tint plus an underline. It sits above the
        // selection/search layers so the link target is obvious, and below the
        // glyphs so the text stays readable and both other layers remain
        // visible around it.
        if (scene.link && scene.link->row == y) {
            const int x0 = std::clamp(scene.link->startCol, 0, cols - 1);
            const int x1 = std::clamp(scene.link->endCol, 0, cols - 1);
            if (x0 <= x1) {
                const SDL_FColor linkColor =
                    toFColor(theme_.resolve(theme_.defaultFg));
                SDL_FColor tint = linkColor;
                tint.a = 0.12f;
                const float left = static_cast<float>(padding + x0 * cw);
                const float right =
                    static_cast<float>(padding + (x1 + 1) * cw);
                batch.addSolidQuad(left, rowTop, right,
                                   rowTop + static_cast<float>(ch), tint);
                const int thickness = ch >= 20 ? 2 : 1;
                const float underlineY = rowTop + ascent + 2.0f;
                batch.addSolidQuad(left, underlineY, right,
                                   underlineY + thickness, linkColor);
            }
        }

        for (int x = 0; x < cols; ++x) {
            const Cell cell = rowCells ? rowCells[x] : screen.cell(x, y);
            if (cell.width() == 0 || cell.isWideRight()) continue;

            const bool reverse = (cell.flags & kCellReverse) != 0;
            const Color fgColor = reverse ? cell.bg : cell.fg;
            const Color bgColor = reverse ? cell.fg : cell.bg;
            SDL_FColor fg = toFColor(theme_.resolve(fgColor));
            const SDL_FColor bg = toFColor(theme_.resolve(bgColor));
            if (cell.flags & kCellDim) fg = halfBlend(fg, bg);

            const uint32_t style = ((cell.flags & kCellBold) ? 1u : 0u) |
                                   ((cell.flags & kCellItalic) ? 2u : 0u);
            const float cellLeft = static_cast<float>(padding + x * cw);
            const int spanPx = (cell.width() >= 2 ? 2 : 1) * cw;
            const float span = static_cast<float>(spanPx);

            // A cell libvterm filled with a base plus combining / ZWJ
            // codepoints is drawn as one cluster; everything else keeps the
            // per-codepoint fast path.
            const std::span<const uint32_t> cluster = screen.cellCluster(x, y);
            if (cluster.size() > 1) {
                text_.addCluster(batch, cellLeft, rowTop + ascent, cluster,
                                 style, spanPx, fg);
            } else if (cell.cp > 0x20) {
                text_.addGlyph(batch, cellLeft, rowTop + ascent, cell.cp,
                               style, spanPx, fg);
            }

            if (cell.flags & kCellUnderline) {
                const int thickness = ch >= 20 ? 2 : 1;
                const float uy = rowTop + ascent + 2.0f;
                batch.addSolidQuad(cellLeft, uy, cellLeft + span,
                                   uy + thickness, fg);
            }
            if (cell.flags & kCellStrike) {
                const float sy = rowTop + static_cast<float>(ch / 2);
                batch.addSolidQuad(cellLeft, sy, cellLeft + span, sy + 1.0f,
                                   fg);
            }
        }
    }

    // IME preedit: drawn at the cursor, underlined, and never sent to the PTY
    // until SDL reports the committed text.
    if (scene.preedit && !scene.preedit->text.empty()) {
        const int startX = std::clamp(scene.preedit->x, 0, cols - 1);
        const int startY = std::clamp(scene.preedit->y, 0, rows - 1);
        const float rowTop =
            static_cast<float>(grid.gridTop() + startY * ch);
        const float underlineY =
            rowTop + std::min(static_cast<float>(ch - 1), ascent + 2.0f);
        const SDL_FColor preeditColor =
            toFColor(theme_.resolve(theme_.defaultFg));

        int cellX = startX;
        float px = static_cast<float>(padding + startX * cw);
        const char* p = scene.preedit->text.data();
        size_t remaining = scene.preedit->text.size();
        // Group a base with the zero-width marks that follow it, exactly like
        // the grid path, so a composing accented character keeps its mark.
        std::array<uint32_t, 6> cluster{};
        while (remaining > 0) {
            const Uint32 cp = SDL_StepUTF8(&p, &remaining);
            if (cp == 0) break;

            size_t count = 1;
            cluster[0] = cp;
            while (remaining > 0 && count < cluster.size()) {
                const char* look = p;
                size_t lookRemaining = remaining;
                const Uint32 next = SDL_StepUTF8(&look, &lookRemaining);
                if (next == 0 || codepointCellWidth(next) > 0) break;
                cluster[count++] = next;
                p = look;
                remaining = lookRemaining;
            }

            const int width = codepointCellWidth(cp);
            if (width <= 0) continue;
            if (cellX + width > cols) break;

            const int span = width * cw;
            if (cp > 0x20) {
                if (count > 1) {
                    text_.addCluster(batch, px, rowTop + ascent,
                                     std::span<const uint32_t>(cluster.data(),
                                                               count),
                                     0, span, preeditColor);
                } else {
                    text_.addGlyph(batch, px, rowTop + ascent, cp, 0, span,
                                   preeditColor);
                }
            }
            batch.addSolidQuad(px, underlineY, px + static_cast<float>(span),
                               underlineY + 1.0f, preeditColor);
            px += static_cast<float>(span);
            cellX += width;
        }
    }

    // Cursor. A block cursor fills the cell and repaints the glyph in the
    // background colour; bar/underline cursors leave the glyph untouched.
    const CursorState cur = screen.cursor();
    const bool composing = scene.preedit && !scene.preedit->text.empty();
    if (!composing && scene.focused && scene.cursorVisible && cur.visible &&
        cur.x >= 0 && cur.x < cols && cur.y >= 0 && cur.y < rows) {
        const Cell cell = screen.cell(cur.x, cur.y);
        const int wide = (cell.width() >= 2 && cur.x + 1 < cols) ? 2 : 1;
        const float x0 = static_cast<float>(padding + cur.x * cw);
        const float y0 = static_cast<float>(grid.gridTop() + cur.y * ch);
        const float cursorRight = x0 + static_cast<float>(wide * cw);
        const float cursorBottom = y0 + static_cast<float>(ch);
        const SDL_FColor cursorColor =
            toFColor(theme_.resolve(theme_.cursor));

        const int shape = cur.shape;
        if (shape == 3) {  // bar
            batch.addSolidQuad(x0, y0, x0 + 2.0f, cursorBottom, cursorColor);
        } else if (shape == 2) {  // underline
            batch.addSolidQuad(x0, cursorBottom - 2.0f, cursorRight,
                               cursorBottom, cursorColor);
        } else {
            batch.addSolidQuad(x0, y0, cursorRight, cursorBottom, cursorColor);

            if (cell.cp > 0x20 && !cell.isWideRight()) {
                const uint32_t style = ((cell.flags & kCellBold) ? 1u : 0u) |
                                       ((cell.flags & kCellItalic) ? 2u : 0u);
                const std::span<const uint32_t> cluster =
                    screen.cellCluster(cur.x, cur.y);
                const SDL_FColor cursorInk =
                    toFColor(theme_.resolve(theme_.defaultBg));
                if (cluster.size() > 1) {
                    text_.addCluster(batch, x0, y0 + ascent, cluster, style,
                                     wide * cw, cursorInk);
                } else {
                    text_.addGlyph(batch, x0, y0 + ascent, cell.cp, style,
                                   wide * cw, cursorInk);
                }
            }
        }
    }
}

}  // namespace pt
