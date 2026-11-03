// Tab strip layout: widths, truncation and hit-testing. No SDL needed.
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include "ui/TabBar.h"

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

std::vector<TabInfo> makeTabs(int count) {
    std::vector<TabInfo> tabs;
    for (int i = 0; i < count; ++i) {
        TabInfo info;
        info.id = i + 1;
        info.title = "Shell " + std::to_string(i + 1);
        info.active = i == 0;
        tabs.push_back(std::move(info));
    }
    return tabs;
}

void testTextWidth() {
    CHECK(tabTextWidth("abc", 8) == 24);
    CHECK(tabTextWidth("", 8) == 0);
    // CJK occupies two cells.
    CHECK(tabTextWidth("\xE4\xB8\xAD", 8) == 16);
    // Invalid UTF-8 must not loop forever or overflow.
    CHECK(tabTextWidth("\xFF", 8) == 8);
    CHECK(tabTextFit("abcdef", 8, 24) == 3);
    CHECK(tabTextFit("abcdef", 8, 1000) == 6);
    CHECK(tabTextFit("abcdef", 8, 0) == 0);
}

void testHeight() {
    CHECK(tabBarHeightFor(18, 0) == 28);
    CHECK(tabBarHeightFor(30, 0) == 40);
    CHECK(tabBarHeightFor(18, 34) == 34);
}

void testSingleTab() {
    const std::vector<TabInfo> tabs = makeTabs(1);
    const TabBarOverlay bar =
        layoutTabBar(900, 30, 8, 18, tabs, 0, 0, false, false);
    CHECK(bar.height == 30);
    CHECK(bar.items.size() == 1);
    CHECK(bar.items[0].active);
    CHECK(bar.items[0].showClose);  // active tab always exposes its cross
    CHECK(bar.items[0].rect.w >= kTabBarTabMinWidth);
    CHECK(bar.items[0].rect.x == 8);
    CHECK(bar.items[0].rect.y + bar.items[0].rect.h <= bar.height);

    // Gear hugs the right edge; plus sits immediately to its left.
    CHECK(bar.gearRect.x + bar.gearRect.w == 900 - 8);
    CHECK(bar.plusRect.x + bar.plusRect.w < bar.gearRect.x);
    CHECK(bar.plusRect.x >= bar.items[0].rect.x + bar.items[0].rect.w);

    CHECK(hitTestTabBar(bar, 880, 15).kind == TabBarHit::Gear);
    CHECK(hitTestTabBar(bar, 20, 15).kind == TabBarHit::Tab);
    CHECK(hitTestTabBar(bar, 20, 15).tabId == 1);
    CHECK(hitTestTabBar(bar, 20, 200).kind == TabBarHit::None);
}

void testHoveredClose() {
    const std::vector<TabInfo> tabs = makeTabs(2);
    const TabBarOverlay bar =
        layoutTabBar(900, 30, 8, 18, tabs, 2, 2, false, false);
    CHECK(!bar.items[0].hovered);
    CHECK(bar.items[1].hovered);
    CHECK(bar.items[1].closeHovered);
    CHECK(bar.items[1].showClose);
    const TabBarItem& item = bar.items[1];
    CHECK(hitTestTabBar(bar, static_cast<float>(item.closeRect.x + 2),
                        static_cast<float>(item.closeRect.y + 2))
              .kind == TabBarHit::Close);
    CHECK(hitTestTabBar(bar, static_cast<float>(item.rect.x + 2),
                        static_cast<float>(item.rect.y + 2))
              .kind == TabBarHit::Tab);
}

void testOverflowCompresses() {
    const std::vector<TabInfo> tabs = makeTabs(20);
    const TabBarOverlay bar =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false);
    CHECK(bar.items.size() == 20);
    int lastRight = 0;
    for (const TabBarItem& item : bar.items) {
        CHECK(item.rect.w <= kTabBarTabMaxWidth);
        CHECK(item.rect.x >= lastRight);
        lastRight = item.rect.x + item.rect.w;
    }
    // Nothing may run into the "+" button.
    CHECK(lastRight <= bar.plusRect.x);
    // Close crosses disappear once tabs are too narrow to hold them.
    for (const TabBarItem& item : bar.items) {
        if (!item.showClose) {
            CHECK(hitTestTabBar(bar, static_cast<float>(item.rect.x + 1),
                                static_cast<float>(item.rect.y + 1))
                      .kind == TabBarHit::Tab);
        }
    }
}

void testZeroWidth() {
    const std::vector<TabInfo> tabs = makeTabs(1);
    const TabBarOverlay bar =
        layoutTabBar(40, 30, 8, 18, tabs, 0, 0, false, false);
    // Degenerate windows must not produce negative rectangles.
    for (const TabBarItem& item : bar.items) {
        CHECK(item.rect.w >= 0);
    }
    CHECK(bar.plusRect.x >= 0);
    CHECK(bar.gearRect.x >= 0);
}

bool insideBar(const Rect& r, int windowW, int barHeight) {
    return r.w >= 0 && r.h >= 0 && r.x >= 0 && r.y >= 0 &&
           r.x + r.w <= windowW && r.y + r.h <= barHeight;
}

void testConfiguredHeightsStayInsideBar() {
    // The app promotes short configured heights; the layout itself must also
    // keep every rectangle inside the strip.
    CHECK(tabBarHeightFor(18, 1) == kTabBarEffectiveMinHeight);
    CHECK(tabBarHeightFor(18, 4) == kTabBarEffectiveMinHeight);
    CHECK(tabBarHeightFor(18, 10) == kTabBarEffectiveMinHeight);
    CHECK(tabBarHeightFor(18, 19) == kTabBarEffectiveMinHeight);
    CHECK(tabBarHeightFor(18, 20) == 20);
    CHECK(tabBarHeightFor(18, 34) == 34);

    const std::vector<TabInfo> tabs = makeTabs(3);
    for (int h : {1, 4, 10, 19, 20}) {
        const TabBarOverlay bar =
            layoutTabBar(600, h, 8, 18, tabs, 0, 0, false, false);
        CHECK(bar.height == h);
        CHECK(insideBar(bar.gearRect, 600, h));
        CHECK(insideBar(bar.plusRect, 600, h));
        for (const TabBarItem& item : bar.items) {
            CHECK(insideBar(item.rect, 600, h));
            CHECK(insideBar(item.textRect, 600, h));
            CHECK(insideBar(item.closeRect, 600, h));
            if (item.showClose) {
                CHECK(item.closeRect.w > 0 && item.closeRect.h > 0);
            }
        }
    }
}

void testNarrowWindowsKeepIconsApart() {
    const std::vector<TabInfo> tabs = makeTabs(1);
    for (int w : {20, 40, 60, 120}) {
        const TabBarOverlay bar =
            layoutTabBar(w, 30, 8, 18, tabs, 0, 0, false, false);
        CHECK(insideBar(bar.gearRect, w, 30));
        CHECK(bar.gearRect.w > 0);
        if (bar.plusRect.w > 0) {
            // No overlap, and the plus never covers or touches the gear.
            CHECK(bar.plusRect.x + bar.plusRect.w <= bar.gearRect.x);
            CHECK(insideBar(bar.plusRect, w, 30));
            CHECK(hitTestTabBar(bar, static_cast<float>(bar.plusRect.x + 1),
                                static_cast<float>(bar.plusRect.y + 1))
                      .kind == TabBarHit::Plus);
        } else {
            // Hidden plus is zero-sized and ignored by hit-testing.
            CHECK(bar.plusRect.w == 0);
            CHECK(hitTestTabBar(bar, 0.0f, 1.0f).kind != TabBarHit::Plus);
        }
        // Tabs stop before whichever icon is further left.
        const int iconLeft =
            bar.plusRect.w > 0 ? bar.plusRect.x : bar.gearRect.x;
        for (const TabBarItem& item : bar.items) {
            if (item.rect.w > 0) {
                CHECK(item.rect.x + item.rect.w <= iconLeft);
            }
        }
    }
    // 120 points is wide enough for both icons.
    const TabBarOverlay wide =
        layoutTabBar(120, 30, 8, 18, tabs, 0, 0, false, false);
    CHECK(wide.plusRect.w > 0);
}

void testManyTabsStayClickable() {
    for (int n : {14, 18, 20, 30}) {
        const std::vector<TabInfo> tabs = makeTabs(n);
        const TabBarOverlay bar =
            layoutTabBar(900, 30, 8, 18, tabs, 0, 0, false, false);
        CHECK(bar.items.size() == static_cast<size_t>(n));
        int lastRight = 0;
        for (const TabBarItem& item : bar.items) {
            // There is enough room for each tab, so none may collapse.
            CHECK(item.rect.w >= 1);
            CHECK(item.rect.x >= lastRight);
            CHECK(item.rect.x + item.rect.w <= bar.plusRect.x);
            lastRight = item.rect.x + item.rect.w;

            CHECK(item.textRect.x >= item.rect.x);
            CHECK(item.textRect.x + item.textRect.w <=
                  item.rect.x + item.rect.w);
            if (item.showClose) {
                CHECK(item.closeRect.w > 0 && item.closeRect.h > 0);
            }
            if (item.closeRect.w > 0) {
                CHECK(item.closeRect.x >= item.rect.x);
                CHECK(item.closeRect.x + item.closeRect.w <=
                      item.rect.x + item.rect.w);
                // The label area must end before the close reserve, so an
                // ellipsis can never be painted over the cross (drawn or not).
                CHECK(item.textRect.x + item.textRect.w <= item.closeRect.x);
            } else {
                CHECK(item.closeRect.h == 0);
            }
            // Clicking inside the tab still reports the tab (or its close).
            const TabBarHitResult hit =
                hitTestTabBar(bar, static_cast<float>(item.rect.x + 1),
                              static_cast<float>(item.rect.y + 1));
            CHECK(hit.kind == TabBarHit::Tab ||
                  hit.kind == TabBarHit::Close);
            CHECK(hit.tabId == item.id);
        }
    }
}

void testEllipsisRoomGeometry() {
    // Long title, active tab: the label rect must still end before the cross.
    std::vector<TabInfo> tabs(1);
    tabs[0].id = 1;
    tabs[0].title = "a-very-long-shell-title-that-will-be-elided";
    tabs[0].active = true;
    const TabBarOverlay bar =
        layoutTabBar(900, 30, 8, 18, tabs, 0, 0, false, false);
    CHECK(bar.items[0].showClose);
    CHECK(bar.items[0].textRect.w >= 8);  // at least one cell
    CHECK(bar.items[0].textRect.x + bar.items[0].textRect.w <=
          bar.items[0].closeRect.x);

    // When a tab is too narrow for a close cross there is no reserve, so the
    // text area occupies the whole padded tab (never a stale close rect).
    const TabBarOverlay narrow =
        layoutTabBar(600, 30, 8, 18, makeTabs(20), 0, 0, false, false);
    for (const TabBarItem& item : narrow.items) {
        CHECK(item.textRect.x >= item.rect.x);
        CHECK(item.textRect.x + item.textRect.w <=
              item.rect.x + item.rect.w);
        if (item.closeRect.w > 0) {
            CHECK(item.textRect.x + item.textRect.w <= item.closeRect.x);
        } else {
            CHECK(item.closeRect.h == 0);
        }
    }

    // Extremely compressed tabs leave less than one cell for the label. The
    // layout must report that honestly; the renderer skips the ellipsis when
    // textRect cannot hold a cell.
    const TabBarOverlay compressed =
        layoutTabBar(100, 30, 8, 18, makeTabs(30), 0, 0, false, false);
    bool sawSubCellText = false;
    for (const TabBarItem& item : compressed.items) {
        CHECK(!item.showClose);
        CHECK(item.closeRect.w == 0 && item.closeRect.h == 0);
        if (item.textRect.w < 8) sawSubCellText = true;
    }
    CHECK(sawSubCellText);
}

}  // namespace

int main() {
    testTextWidth();
    testHeight();
    testSingleTab();
    testHoveredClose();
    testOverflowCompresses();
    testZeroWidth();
    testConfiguredHeightsStayInsideBar();
    testNarrowWindowsKeepIconsApart();
    testManyTabsStayClickable();
    testEllipsisRoomGeometry();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d tabbar check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("tabbar: all checks passed\n");
    return 0;
}
