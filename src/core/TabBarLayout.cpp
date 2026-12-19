#include "core/TabBarLayout.h"

#include <algorithm>
#include <cstdint>

namespace pt {
namespace {

struct Decoded {
    uint32_t cp = '?';
    size_t len = 1;
};

Decoded decodeUtf8(const std::string& s, size_t i) {
    const auto byte = [&](size_t k) {
        return static_cast<unsigned char>(s[k]);
    };
    const unsigned char c = byte(i);
    Decoded d;
    if (c < 0x80) {
        d.cp = c;
        d.len = 1;
    } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
        d.cp = ((c & 0x1Fu) << 6) | (byte(i + 1) & 0x3Fu);
        d.len = 2;
    } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
        d.cp = ((c & 0x0Fu) << 12) | ((byte(i + 1) & 0x3Fu) << 6) |
               (byte(i + 2) & 0x3Fu);
        d.len = 3;
    } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
        d.cp = ((c & 0x07u) << 18) | ((byte(i + 1) & 0x3Fu) << 12) |
               ((byte(i + 2) & 0x3Fu) << 6) | (byte(i + 3) & 0x3Fu);
        d.len = 4;
    }
    return d;
}

}  // namespace

int tabTextWidth(const std::string& utf8, int cellWidth) {
    if (cellWidth <= 0) return 0;
    int cells = 0;
    for (size_t i = 0; i < utf8.size();) {
        const Decoded d = decodeUtf8(utf8, i);
        i += d.len;
        const int w = codepointCellWidth(d.cp);
        if (w > 0) cells += w;
    }
    return cells * cellWidth;
}

size_t tabTextFit(const std::string& utf8, int cellWidth, int maxWidth) {
    if (cellWidth <= 0 || maxWidth <= 0) return 0;
    int cells = 0;
    size_t i = 0;
    while (i < utf8.size()) {
        const Decoded d = decodeUtf8(utf8, i);
        const int w = codepointCellWidth(d.cp);
        if (w > 0 && (cells + w) * cellWidth > maxWidth) break;
        if (w > 0) cells += w;
        i += d.len;
    }
    return i;
}

int tabBarHeightFor(int cellHeight, int configuredHeight) {
    if (configuredHeight > 0) {
        return std::max(kTabBarEffectiveMinHeight, configuredHeight);
    }
    return std::max(kTabBarMinHeight, cellHeight + 10);
}

TabBarOverlay layoutTabBar(int windowW, int barHeight, int cellWidth,
                           int cellHeight, const std::vector<TabInfo>& tabs,
                           int hoveredTabId, int hoveredCloseId,
                           bool hoveredPlus, bool hoveredGear,
                           int scrollOffset) {
    TabBarOverlay bar;
    layoutTabBarInto(bar, windowW, barHeight, cellWidth, cellHeight, tabs,
                     hoveredTabId, hoveredCloseId, hoveredPlus, hoveredGear,
                     scrollOffset);
    return bar;
}

void layoutTabBarInto(TabBarOverlay& bar, int windowW, int barHeight,
                      int cellWidth, int cellHeight,
                      const std::vector<TabInfo>& tabs, int hoveredTabId,
                      int hoveredCloseId, bool hoveredPlus, bool hoveredGear,
                      int scrollOffset) {
    bar.height = barHeight;
    bar.items.clear();
    bar.plusRect = Rect{};
    bar.gearRect = Rect{};
    bar.plusHovered = false;
    bar.gearHovered = false;
    bar.viewLeft = 0;
    bar.viewRight = 0;
    bar.contentWidth = 0;
    bar.scrollOffset = 0;
    if (barHeight <= 0) return;
    (void)cellHeight;  // reserved for taller icon metrics
    windowW = std::max(0, windowW);

    constexpr int kInset = 8;
    constexpr int kIconGap = 6;
    constexpr int kTabGap = 4;
    constexpr int kTabPadX = 10;
    constexpr int kCloseSize = 16;
    constexpr int kCloseGap = 4;

    // Icons must always fit inside the strip: a short configured bar (the app
    // promotes heights below kTabBarEffectiveMinHeight, but this function is
    // also called directly) must not produce negative y coordinates.
    int plusIcon = std::clamp(barHeight - 6, 18, 28);
    int gearIcon = std::clamp(barHeight - 12, 14, 20);
    plusIcon = std::min(plusIcon, std::min(barHeight, windowW));
    gearIcon = std::min(gearIcon, std::min(barHeight, windowW));

    const int gearX = std::clamp(windowW - kInset - gearIcon, 0,
                                 std::max(0, windowW - gearIcon));
    bar.gearRect = Rect{gearX, std::max(0, (barHeight - gearIcon) / 2),
                        gearIcon, gearIcon};
    bar.gearHovered = hoveredGear && gearIcon > 0;

    // Hide the plus button when the window cannot hold it beside the gear.
    // A zero-sized rect is ignored by hitTestTabBar, so it can never steal a
    // click from the gear or the tabs.
    const int plusX = gearX - kIconGap - plusIcon;
    const bool plusVisible = plusIcon > 0 && plusX >= kInset;
    if (plusVisible) {
        bar.plusRect = Rect{plusX, std::max(0, (barHeight - plusIcon) / 2),
                            plusIcon, plusIcon};
        bar.plusHovered = hoveredPlus;
    } else {
        bar.plusRect = Rect{};
        bar.plusHovered = false;
    }

    const int n = static_cast<int>(tabs.size());
    const int tabsLeft = kInset;
    const int tabsRight = (plusVisible ? plusX : gearX) - kTabGap;
    const int available = std::max(0, tabsRight - tabsLeft);
    const int viewportWidth = available;
    bar.viewLeft = tabsLeft;
    bar.viewRight = std::max(tabsLeft, tabsRight);

    const int tabTop = std::min(4, std::max(0, barHeight - 1));
    const int tabH = std::max(1, barHeight - tabTop);

    auto fillItem = [&](TabBarItem& item, const TabInfo& info, int x, int w) {
        item.id = info.id;
        item.title = info.title;
        item.rect = Rect{x, tabTop, w, tabH};
        item.active = info.active;
        item.hovered = info.id == hoveredTabId || info.id == hoveredCloseId;
        item.closeHovered = info.id == hoveredCloseId;
        item.closeRect = Rect{};
        item.showClose = false;

        const int closeSize = std::min(kCloseSize, tabH);
        const bool canClose = w >= kTabPadX * 2 + kCloseSize &&
                              closeSize == kCloseSize;
        item.showClose = canClose && (item.active || item.hovered);
        if (canClose) {
            item.closeRect =
                Rect{x + w - kTabPadX - kCloseSize,
                     tabTop + std::max(0, (tabH - kCloseSize) / 2),
                     kCloseSize, kCloseSize};
        }
        // A cross the viewport cuts is invisible, so it must neither paint
        // nor capture a click; the tab then behaves like one without a cross.
        // This holds for idle tabs too: their reserved rect is only meaningful
        // while it is actually on screen.
        if (item.closeRect.w > 0 &&
            (item.closeRect.x < bar.viewLeft ||
             item.closeRect.x + item.closeRect.w > bar.viewRight)) {
            item.closeRect = Rect{};
        }
        item.showClose = item.showClose && item.closeRect.w > 0;

        // The label never runs into the close button (or the strip edge). An
        // ellipsis is therefore only ever drawn inside this rect; the renderer
        // also refuses to draw one when the rect is narrower than a cell. The
        // close reserve is kept even when the cross itself is out of view, so
        // a scrolling tab does not reflow its title.
        const int padX = std::min(kTabPadX, w / 2);
        const int textLeft = x + padX;
        int textRight = x + w - padX;
        if (canClose) {
            const int closeLeft = x + w - kTabPadX - kCloseSize;
            textRight = std::min(textRight, closeLeft - kCloseGap);
        }
        item.textRect =
            Rect{textLeft, tabTop, std::max(0, textRight - textLeft), tabH};
    };

    const auto desiredWidth = [&](const TabInfo& info) {
        const int closeReserve = kCloseGap + kCloseSize;
        const int desired = tabTextWidth(info.title, cellWidth) +
                            kTabPadX * 2 + closeReserve;
        return std::clamp(desired, kTabBarTabMinWidth, kTabBarTabMaxWidth);
    };

    // Does the whole row fit at its preferred widths? Only then may the tabs
    // be squeezed the way the fixed-width layout always did; when it does not
    // fit, keeping every tab readable is more important than showing the row
    // without a scrollbar.
    long long desiredTotal = 0;
    for (const TabInfo& info : tabs) desiredTotal += desiredWidth(info);
    if (n > 1) {
        desiredTotal += static_cast<long long>(kTabGap) * (n - 1);
    }
    const bool overflow = n > 0 && desiredTotal > available;

    if (!overflow) {
        // Squeeze the inter-tab gaps before shrinking tabs, exactly as before:
        // a large tab count that still fits may leave every tab at least one
        // pixel wide while there is any space at all.
        int tabGap = kTabGap;
        if (n > 1) {
            tabGap = available > 0
                         ? std::min(kTabGap, (available - n) / (n - 1))
                         : 0;
            tabGap = std::max(0, tabGap);
        }
        const int budget =
            n > 0 ? std::max(0, (available - tabGap * (n - 1)) / n) : 0;

        bar.items.resize(tabs.size());
        int x = tabsLeft;
        for (size_t i = 0; i < tabs.size(); ++i) {
            const TabInfo& info = tabs[i];
            int w = desiredWidth(info);
            w = budget > 0 ? std::min(w, budget) : 0;
            fillItem(bar.items[i], info, x, w);
            x += w + tabGap;
        }
        bar.contentWidth =
            n > 0 ? std::max(0, x - tabGap - tabsLeft) : 0;
        bar.scrollOffset = 0;
        return;
    }

    // Overflow: the row keeps its preferred widths in content coordinates and
    // scrolls behind the fixed icons. A window narrower than one tab is the
    // one case where a tab is clamped to the viewport instead, so a sliver of
    // it can still be seen and clicked.
    std::vector<int> widths(static_cast<size_t>(n));
    int contentWidth = 0;
    for (int i = 0; i < n; ++i) {
        if (available <= 0) {
            widths[static_cast<size_t>(i)] = 0;
        } else if (available < kTabBarTabMinWidth) {
            widths[static_cast<size_t>(i)] =
                std::min(desiredWidth(tabs[static_cast<size_t>(i)]),
                         available);
        } else {
            widths[static_cast<size_t>(i)] =
                desiredWidth(tabs[static_cast<size_t>(i)]);
        }
        contentWidth += widths[static_cast<size_t>(i)];
        if (i + 1 < n) contentWidth += kTabGap;
    }
    if (available <= 0) contentWidth = 0;

    const int maxScroll = std::max(0, contentWidth - viewportWidth);
    const int scroll = std::clamp(scrollOffset, 0, maxScroll);

    bar.items.resize(tabs.size());
    int contentX = 0;
    for (int i = 0; i < n; ++i) {
        const int w = widths[static_cast<size_t>(i)];
        fillItem(bar.items[static_cast<size_t>(i)],
                 tabs[static_cast<size_t>(i)],
                 tabsLeft + contentX - scroll, w);
        contentX += w + kTabGap;
    }
    bar.contentWidth = contentWidth;
    bar.scrollOffset = scroll;
}

int tabBarScrollToTab(const TabBarOverlay& bar, int tabId, int currentScroll) {
    const int viewportWidth = std::max(0, bar.viewRight - bar.viewLeft);
    const int maxScroll = std::max(0, bar.contentWidth - viewportWidth);
    int scroll = std::clamp(currentScroll, 0, maxScroll);
    if (tabId == 0 || bar.height <= 0) return scroll;

    for (const TabBarItem& item : bar.items) {
        if (item.id != tabId || item.rect.w <= 0) continue;
        // The item's rect was laid out at bar.scrollOffset; recover its
        // position in content coordinates before deciding which way to move.
        const int contentLeft =
            item.rect.x - bar.viewLeft + bar.scrollOffset;
        const int contentRight = contentLeft + item.rect.w;
        if (contentLeft < scroll) {
            scroll = contentLeft;
        } else if (contentRight > scroll + viewportWidth) {
            scroll = contentRight - viewportWidth;
        }
        break;
    }
    return std::clamp(scroll, 0, maxScroll);
}

TabBarHitResult hitTestTabBar(const TabBarOverlay& bar, float x, float y) {
    TabBarHitResult hit;
    if (bar.height <= 0 || y < 0.0f || y >= static_cast<float>(bar.height)) {
        return hit;
    }
    if (bar.gearRect.contains(static_cast<int>(x), static_cast<int>(y))) {
        hit.kind = TabBarHit::Gear;
        return hit;
    }
    if (bar.plusRect.contains(static_cast<int>(x), static_cast<int>(y))) {
        hit.kind = TabBarHit::Plus;
        return hit;
    }
    // Tabs only exist inside the scroll viewport: one scrolled under the gear
    // or off the left edge is not clickable, even though its full rect is
    // still recorded for the reveal helper.
    const int px = static_cast<int>(x);
    if (px < bar.viewLeft || px >= bar.viewRight) return hit;
    for (const TabBarItem& item : bar.items) {
        if (item.rect.w <= 0 || item.rect.h <= 0) continue;
        if (item.showClose &&
            item.closeRect.contains(px, static_cast<int>(y))) {
            hit.kind = TabBarHit::Close;
            hit.tabId = item.id;
            return hit;
        }
        if (item.rect.contains(px, static_cast<int>(y))) {
            hit.kind = TabBarHit::Tab;
            hit.tabId = item.id;
            return hit;
        }
    }
    return hit;
}

}  // namespace pt
