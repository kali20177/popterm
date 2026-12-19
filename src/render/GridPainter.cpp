// Grid layers: background runs, selection, glyphs, preedit and cursor.
#include "render/GridPainter.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <span>
#include <utility>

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

void GridPainter::buildPlan(const PaneScene& pane, bool windowFocused,
                            GridPaintPlan& out) const {
    out.clear();
    const ScreenView& screen = *pane.screen;
    const int ch = text_.cellHeight();
    const float ascent = text_.ascent();
    const int cols = screen.cols();
    const int rows = screen.rows();

    const auto addRun = [&](int row, int col, int end,
                            const SDL_FColor& color) {
        GridPaintPlan::Op op;
        op.kind = GridPaintPlan::Op::Kind::Run;
        op.row = row;
        op.col = col;
        op.end = end;
        op.color = color;
        out.ops.push_back(std::move(op));
    };
    const auto addRule = [&](int row, int col, int end, float yOffset,
                             int thickness, const SDL_FColor& color) {
        GridPaintPlan::Op op;
        op.kind = GridPaintPlan::Op::Kind::Rule;
        op.row = row;
        op.col = col;
        op.end = end;
        op.yOffset = yOffset;
        op.thickness = thickness;
        op.color = color;
        out.ops.push_back(std::move(op));
    };
    const auto addGlyph = [&](int row, int col, int spanCols, uint32_t cp,
                              uint32_t style, const SDL_FColor& color,
                              std::span<const uint32_t> cluster) {
        GridPaintPlan::Op op;
        op.kind = GridPaintPlan::Op::Kind::Glyph;
        op.row = row;
        op.col = col;
        op.end = spanCols;
        op.cp = cp;
        op.style = style;
        op.color = color;
        if (cluster.size() > 1) {
            op.cluster.assign(cluster.begin(), cluster.end());
        }
        out.ops.push_back(std::move(op));
    };

    // Adjacent cells and rows share boundary indices, so replaying the same
    // boundary with the current snap keeps backgrounds touching on physical
    // pixel edges instead of leaving gaps or overlaps.
    // Search highlights are sorted by display row; the cursor advances once
    // per row so planning stays O(rows + highlights), not O(rows * matches).
    size_t nextHighlight = 0;

    for (int y = 0; y < rows; ++y) {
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
                addRun(y, runStart, x, toFColor(runRgb));
                runStart = -1;
            }
            if (visible) {
                runStart = x;
                runRgb = rgb;
            }
        }
        if (runStart >= 0) {
            addRun(y, runStart, cols, toFColor(runRgb));
        }

        // Selection highlight sits between the background and the glyphs, so
        // text stays legible while the row is highlighted.
        if (pane.selection && !pane.selection->empty() &&
            y >= pane.selection->startY && y <= pane.selection->endY) {
            const int x0 = std::max(
                0, y == pane.selection->startY ? pane.selection->startX : 0);
            const int x1 =
                std::min(cols - 1, y == pane.selection->endY
                                       ? pane.selection->endX
                                       : cols - 1);
            if (x0 <= x1) {
                SDL_FColor sel = toFColor(theme_.resolve(theme_.selection));
                sel.a = 0.45f;
                addRun(y, x0, x1 + 1, sel);
            }
        }

        // Search matches sit above the selection (the active search result
        // must stay visible even over a selected range) and below the glyphs,
        // so text stays readable in both tints.
        while (nextHighlight < pane.searchHighlights.size() &&
               pane.searchHighlights[nextHighlight].row < y) {
            ++nextHighlight;
        }
        for (size_t i = nextHighlight;
             i < pane.searchHighlights.size() &&
             pane.searchHighlights[i].row == y;
             ++i) {
            const SearchHighlight& hl = pane.searchHighlights[i];
            const int x0 = std::clamp(hl.startCol, 0, cols - 1);
            const int x1 = std::clamp(hl.endCol, 0, cols - 1);
            if (x0 > x1) continue;
            SDL_FColor tint = toFColor(theme_.resolve(theme_.selection));
            tint.a = hl.current ? 0.62f : 0.30f;
            addRun(y, x0, x1 + 1, tint);
        }

        // Hovered link: an underline only. It sits below the glyphs, so the
        // text keeps its own colour and the row around it stays untouched;
        // only the hovered row is repainted. App sets the span for both an
        // OSC 8 link and a visible-text URL.
        if (pane.link && pane.link->row == y) {
            const int x0 = std::clamp(pane.link->startCol, 0, cols - 1);
            const int x1 = std::clamp(pane.link->endCol, 0, cols - 1);
            if (x0 <= x1) {
                const SDL_FColor linkColor =
                    toFColor(theme_.resolve(theme_.defaultFg));
                const int thickness = ch >= 20 ? 2 : 1;
                addRule(y, x0, x1 + 1, ascent + 2.0f, thickness, linkColor);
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
            const int spanCols = cell.width() >= 2 ? 2 : 1;

            // A cell libvterm filled with a base plus combining / ZWJ
            // codepoints is drawn as one cluster; everything else keeps the
            // per-codepoint fast path.
            const std::span<const uint32_t> cluster = screen.cellCluster(x, y);
            if (cluster.size() > 1) {
                addGlyph(y, x, spanCols, cell.cp, style, fg, cluster);
            } else if (cell.cp > 0x20) {
                addGlyph(y, x, spanCols, cell.cp, style, fg, {});
            }

            if (cell.flags & kCellUnderline) {
                const int thickness = ch >= 20 ? 2 : 1;
                addRule(y, x, x + spanCols, ascent + 2.0f, thickness, fg);
            }
            if (cell.flags & kCellStrike) {
                addRule(y, x, x + spanCols, static_cast<float>(ch / 2), 1,
                        fg);
            }
        }
    }

    // IME preedit: drawn at the cursor, underlined, and never sent to the PTY
    // until SDL reports the committed text.
    if (pane.preedit && !pane.preedit->text.empty()) {
        const int startX = std::clamp(pane.preedit->x, 0, cols - 1);
        const int startY = std::clamp(pane.preedit->y, 0, rows - 1);
        const float underlineOffset =
            std::min(static_cast<float>(ch - 1), ascent + 2.0f);
        const SDL_FColor preeditColor =
            toFColor(theme_.resolve(theme_.defaultFg));

        int cellX = startX;
        const char* p = pane.preedit->text.data();
        size_t remaining = pane.preedit->text.size();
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

            if (cp > 0x20) {
                addGlyph(startY, cellX, width, cp, 0, preeditColor,
                         std::span<const uint32_t>(cluster.data(), count));
            }
            addRule(startY, cellX, cellX + width, underlineOffset, 1,
                    preeditColor);
            cellX += width;
        }
    }

    // Cursor. A block cursor fills the cell and repaints the glyph in the
    // background colour; bar/underline cursors leave the glyph untouched.
    const CursorState cur = screen.cursor();
    const bool composing = pane.preedit && !pane.preedit->text.empty();
    if (!composing && windowFocused && pane.focused && pane.cursorVisible &&
        cur.visible && cur.x >= 0 && cur.x < cols && cur.y >= 0 &&
        cur.y < rows) {
        const Cell cell = screen.cell(cur.x, cur.y);
        const int wide = (cell.width() >= 2 && cur.x + 1 < cols) ? 2 : 1;
        GridPaintPlan::Op op;
        op.kind = GridPaintPlan::Op::Kind::Cursor;
        op.row = cur.y;
        op.col = cur.x;
        op.end = wide;
        op.shape = cur.shape;
        op.color = toFColor(theme_.resolve(theme_.cursor));
        op.ink = toFColor(theme_.resolve(theme_.defaultBg));
        if (cell.cp > 0x20 && !cell.isWideRight()) {
            op.cp = cell.cp;
            op.style = ((cell.flags & kCellBold) ? 1u : 0u) |
                       ((cell.flags & kCellItalic) ? 2u : 0u);
            const std::span<const uint32_t> cluster =
                screen.cellCluster(cur.x, cur.y);
            if (cluster.size() > 1) {
                op.cluster.assign(cluster.begin(), cluster.end());
            }
        }
        out.ops.push_back(std::move(op));
    }
}

void GridPainter::paintPlan(QuadBatch& batch, const GridPaintPlan& plan,
                            const GridGeometry& grid,
                            const PixelSnap& snap) const {
    const int cw = text_.cellWidth();
    const int ch = text_.cellHeight();
    const float ascent = text_.ascent();
    const int left = grid.gridLeft();
    const int top = grid.gridTop();
    const auto gridX = [&](int col) { return snap.gridX(left, cw, col); };
    const auto gridY = [&](int row) { return snap.gridY(top, ch, row); };

    for (const GridPaintPlan::Op& op : plan.ops) {
        switch (op.kind) {
            case GridPaintPlan::Op::Kind::Run:
                batch.addSolidQuad(gridX(op.col), gridY(op.row),
                                   gridX(op.end), gridY(op.row + 1),
                                   op.color);
                break;
            case GridPaintPlan::Op::Kind::Rule: {
                const float y = snap.y(gridY(op.row) + op.yOffset);
                batch.addSolidQuad(
                    gridX(op.col), y, gridX(op.end),
                    y + snap.height(static_cast<float>(op.thickness)),
                    op.color);
                break;
            }
            case GridPaintPlan::Op::Kind::Glyph: {
                const float cellLeft = gridX(op.col);
                const float baseline = gridY(op.row) + ascent;
                const int spanPx = op.end * cw;
                if (op.cluster.size() > 1) {
                    text_.addCluster(batch, cellLeft, baseline, op.cluster,
                                     op.style, spanPx, op.color);
                } else if (op.cp > 0x20) {
                    text_.addGlyph(batch, cellLeft, baseline, op.cp, op.style,
                                   spanPx, op.color);
                }
                break;
            }
            case GridPaintPlan::Op::Kind::Cursor: {
                const float x0 = gridX(op.col);
                const float y0 = gridY(op.row);
                const float cursorRight = gridX(op.col + op.end);
                const float cursorBottom = gridY(op.row + 1);
                if (op.shape == 3) {  // bar
                    batch.addSolidQuad(x0, y0, x0 + snap.width(2.0f),
                                       cursorBottom, op.color);
                } else if (op.shape == 2) {  // underline
                    batch.addSolidQuad(x0,
                                       cursorBottom - snap.height(2.0f),
                                       cursorRight, cursorBottom, op.color);
                } else {
                    batch.addSolidQuad(x0, y0, cursorRight, cursorBottom,
                                       op.color);
                    if (op.cp > 0x20) {
                        if (op.cluster.size() > 1) {
                            text_.addCluster(batch, x0, y0 + ascent,
                                             op.cluster, op.style,
                                             op.end * cw, op.ink);
                        } else {
                            text_.addGlyph(batch, x0, y0 + ascent, op.cp,
                                           op.style, op.end * cw, op.ink);
                        }
                    }
                }
                break;
            }
        }
    }
}

void GridPainter::paint(QuadBatch& batch, const PaneScene& pane,
                        const GridGeometry& grid, bool windowFocused,
                        const PixelSnap& snap) const {
    GridPaintPlan plan;
    buildPlan(pane, windowFocused, plan);
    paintPlan(batch, plan, grid, snap);
}

}  // namespace pt
