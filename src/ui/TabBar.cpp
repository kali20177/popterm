#include "ui/TabBar.h"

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
    if (configuredHeight > 0) return configuredHeight;
    return std::max(kTabBarMinHeight, cellHeight + 10);
}

TabBarOverlay layoutTabBar(int windowW, int barHeight, int cellWidth,
                           int cellHeight, const std::vector<TabInfo>& tabs,
                           int hoveredTabId, int hoveredCloseId,
                           bool hoveredPlus, bool hoveredGear) {
    TabBarOverlay bar;
    bar.height = barHeight;
    if (barHeight <= 0) return bar;
    (void)cellHeight;  // reserved for taller icon metrics

    constexpr int kInset = 8;
    constexpr int kIconGap = 6;
    constexpr int kTabGap = 4;
    constexpr int kTabPadX = 10;
    constexpr int kCloseSize = 16;
    constexpr int kCloseGap = 4;
    const int plusIcon = std::clamp(barHeight - 6, 18, 28);
    const int gearIcon = std::clamp(barHeight - 12, 14, 20);

    const int gearX = std::max(kInset, windowW - kInset - gearIcon);
    bar.gearRect = Rect{gearX, (barHeight - gearIcon) / 2, gearIcon, gearIcon};
    bar.gearHovered = hoveredGear;

    const int plusX = std::max(kInset, gearX - kIconGap - plusIcon);
    bar.plusRect =
        Rect{plusX, (barHeight - plusIcon) / 2, plusIcon, plusIcon};
    bar.plusHovered = hoveredPlus;

    const int n = static_cast<int>(tabs.size());
    const int tabsLeft = kInset;
    const int tabsRight = plusX - kTabGap;
    const int available = std::max(0, tabsRight - tabsLeft);
    const int budget =
        n > 0 ? std::max(0, (available - kTabGap * (n - 1)) / n) : 0;

    const int tabTop = 4;
    const int tabH = std::max(0, barHeight - tabTop);

    int x = tabsLeft;
    for (const TabInfo& info : tabs) {
        const int closeReserve = kCloseGap + kCloseSize;
        const int desired = tabTextWidth(info.title, cellWidth) +
                            kTabPadX * 2 + closeReserve;
        int w = std::clamp(desired, kTabBarTabMinWidth, kTabBarTabMaxWidth);
        if (budget > 0 && w > budget) w = budget;
        if (budget == 0) w = 0;

        TabBarItem item;
        item.id = info.id;
        item.title = info.title;
        item.rect = Rect{x, tabTop, w, tabH};
        item.active = info.active;
        item.hovered = info.id == hoveredTabId || info.id == hoveredCloseId;
        item.closeHovered = info.id == hoveredCloseId;
        item.showClose =
            w >= kTabPadX * 2 + kCloseSize && (item.active || item.hovered);
        item.closeRect =
            Rect{x + w - kTabPadX - kCloseSize,
                 tabTop + std::max(0, (tabH - kCloseSize) / 2), kCloseSize,
                 kCloseSize};
        bar.items.push_back(std::move(item));

        x += w + kTabGap;
    }

    return bar;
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
    for (const TabBarItem& item : bar.items) {
        if (item.rect.w <= 0 || item.rect.h <= 0) continue;
        if (item.showClose &&
            item.closeRect.contains(static_cast<int>(x),
                                    static_cast<int>(y))) {
            hit.kind = TabBarHit::Close;
            hit.tabId = item.id;
            return hit;
        }
        if (item.rect.contains(static_cast<int>(x), static_cast<int>(y))) {
            hit.kind = TabBarHit::Tab;
            hit.tabId = item.id;
            return hit;
        }
    }
    return hit;
}

}  // namespace pt
