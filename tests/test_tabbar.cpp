// Tab strip layout: widths, truncation and hit-testing. No SDL needed.
#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <string>
#include <vector>

#include "core/TabBarLayout.h"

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

// Drag-reorder is a pure array move: the source lands exactly on the target
// slot, everything else keeps its relative order, and equal/out-of-range
// requests change nothing.
void testMoveItem() {
    std::vector<int> items{1, 2, 3, 4};

    // Forward move: the elements in between shift left.
    CHECK(moveItem(items, 0, 2));
    CHECK(items == (std::vector<int>{2, 3, 1, 4}));

    // Backward move: the elements in between shift right.
    CHECK(moveItem(items, 3, 0));
    CHECK(items == (std::vector<int>{4, 2, 3, 1}));

    // Neighbouring positions.
    CHECK(moveItem(items, 1, 2));
    CHECK(items == (std::vector<int>{4, 3, 2, 1}));

    // Dropping on the own position is not a change.
    CHECK(!moveItem(items, 2, 2));
    CHECK(items == (std::vector<int>{4, 3, 2, 1}));

    // Out-of-range indices leave the row untouched.
    CHECK(!moveItem(items, 4, 0));
    CHECK(!moveItem(items, 0, 4));
    CHECK(items == (std::vector<int>{4, 3, 2, 1}));
    std::vector<int> empty;
    CHECK(!moveItem(empty, 0, 0));

    // The real element type (move-only values) rotates without copying.
    std::vector<std::string> names{"a", "b", "c"};
    CHECK(moveItem(names, 2, 0));
    CHECK(names == (std::vector<std::string>{"c", "a", "b"}));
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

int viewportWidth(const TabBarOverlay& bar) {
    return std::max(0, bar.viewRight - bar.viewLeft);
}

bool intersectsViewport(const TabBarOverlay& bar, const Rect& r) {
    return r.w > 0 && r.h > 0 && r.x < bar.viewRight &&
           r.x + r.w > bar.viewLeft;
}

void testOverflowScrolls() {
    const std::vector<TabInfo> tabs = makeTabs(20);
    const TabBarOverlay bar =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false);
    CHECK(bar.items.size() == 20);
    CHECK(bar.viewLeft == 8);
    CHECK(bar.viewRight > bar.viewLeft);
    // The row is wider than the viewport, so it scrolls instead of squeezing
    // every label into an unreadable sliver.
    CHECK(bar.contentWidth > viewportWidth(bar));
    CHECK(bar.scrollOffset == 0);
    CHECK(bar.items[0].rect.x == bar.viewLeft);
    CHECK(bar.items[0].rect.w >= kTabBarTabMinWidth);

    for (size_t i = 0; i < bar.items.size(); ++i) {
        const TabBarItem& item = bar.items[i];
        CHECK(item.rect.w >= kTabBarTabMinWidth);
        CHECK(item.rect.w <= kTabBarTabMaxWidth);
        if (i > 0) {
            CHECK(item.rect.x > bar.items[i - 1].rect.x);
            CHECK(item.rect.x >= bar.items[i - 1].rect.x +
                                     bar.items[i - 1].rect.w);
        }
        // Tabs entirely outside the viewport must not show a close cross.
        if (!intersectsViewport(bar, item.rect)) {
            CHECK(!item.showClose);
            CHECK(item.closeRect.w == 0 && item.closeRect.h == 0);
        }
    }
    // The row really runs past the fixed gear/plus area.
    const TabBarItem& last = bar.items.back();
    CHECK(last.rect.x + last.rect.w > bar.viewRight);
}

void testScrollOffsetsShiftContent() {
    const std::vector<TabInfo> tabs = makeTabs(20);
    const TabBarOverlay at0 =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false, 0);
    const int maxScroll = at0.contentWidth - viewportWidth(at0);
    CHECK(maxScroll > 0);
    CHECK(maxScroll > 100);

    // A mid-row offset shifts every content rect by exactly that amount and
    // never changes widths or the total content width.
    const TabBarOverlay at100 =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false, 100);
    CHECK(at100.scrollOffset == 100);
    CHECK(at100.contentWidth == at0.contentWidth);
    for (size_t i = 0; i < at0.items.size(); ++i) {
        CHECK(at100.items[i].rect.x == at0.items[i].rect.x - 100);
        CHECK(at100.items[i].rect.w == at0.items[i].rect.w);
        CHECK(at100.items[i].textRect.x == at0.items[i].textRect.x - 100);
    }

    // The offset clamps at both ends instead of exposing empty space.
    const TabBarOverlay negative =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false, -500);
    CHECK(negative.scrollOffset == 0);
    CHECK(negative.items[0].rect.x == at0.items[0].rect.x);

    const TabBarOverlay beyond = layoutTabBar(600, 30, 8, 18, tabs, 0, 0,
                                              false, false, maxScroll + 500);
    CHECK(beyond.scrollOffset == maxScroll);
    const TabBarItem& last = beyond.items.back();
    CHECK(last.rect.x + last.rect.w == beyond.viewRight);
}

void testHitTestClipsToViewport() {
    const std::vector<TabInfo> tabs = makeTabs(20);
    const TabBarOverlay bar =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false, 50);
    const float y = static_cast<float>(bar.items[0].rect.y + 2);

    // The first tab starts left of the viewport; only its visible part is
    // clickable, so a point over its hidden left part reports None.
    const TabBarItem& first = bar.items[0];
    CHECK(first.rect.x < bar.viewLeft);
    CHECK(hitTestTabBar(bar, static_cast<float>(first.rect.x + 1), y).kind ==
          TabBarHit::None);
    const TabBarHitResult visible =
        hitTestTabBar(bar, static_cast<float>(bar.viewLeft + 1), y);
    CHECK(visible.kind == TabBarHit::Tab);
    CHECK(visible.tabId == first.id);

    // A tab scrolled past the right edge (under the gear/plus) cannot be
    // clicked at its recorded rect.
    const TabBarItem& last = bar.items.back();
    CHECK(last.rect.x >= bar.viewRight);
    CHECK(hitTestTabBar(bar, static_cast<float>(last.rect.x + 1), y).kind ==
          TabBarHit::None);
    CHECK(hitTestTabBar(bar, static_cast<float>(bar.viewRight), y).kind ==
          TabBarHit::None);

    // The tab that straddles the right edge stays clickable up to the edge.
    bool sawStraddling = false;
    for (const TabBarItem& item : bar.items) {
        if (item.rect.x < bar.viewRight &&
            item.rect.x + item.rect.w > bar.viewRight) {
            const TabBarHitResult hit = hitTestTabBar(
                bar, static_cast<float>(bar.viewRight - 1), y);
            CHECK(hit.tabId == item.id);
            sawStraddling = true;
        }
    }
    CHECK(sawStraddling);

    // The fixed icons stay outside the scroll viewport and keep working.
    CHECK(hitTestTabBar(bar, static_cast<float>(bar.gearRect.x + 1),
                        static_cast<float>(bar.gearRect.y + 1))
              .kind == TabBarHit::Gear);
    if (bar.plusRect.w > 0) {
        CHECK(hitTestTabBar(bar, static_cast<float>(bar.plusRect.x + 1),
                            static_cast<float>(bar.plusRect.y + 1))
                  .kind == TabBarHit::Plus);
    }
}

void testActiveTabReveal() {
    std::vector<TabInfo> tabs = makeTabs(20);
    tabs[0].active = false;
    tabs[19].active = true;
    const TabBarOverlay bar =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false, 0);
    const int maxScroll = bar.contentWidth - viewportWidth(bar);

    // Bringing the last tab into view scrolls to the very end.
    CHECK(tabBarScrollToTab(bar, 20, 0) == maxScroll);

    const TabBarOverlay shown =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false, maxScroll);
    const TabBarItem& last = shown.items.back();
    CHECK(last.rect.x >= shown.viewLeft);
    CHECK(last.rect.x + last.rect.w <= shown.viewRight);

    // A middle tab is revealed too, and the first tab scrolls back to zero.
    const int midScroll = tabBarScrollToTab(bar, 10, 0);
    CHECK(midScroll > 0);
    const TabBarOverlay mid =
        layoutTabBar(600, 30, 8, 18, tabs, 0, 0, false, false, midScroll);
    const TabBarItem& middle = mid.items[9];
    CHECK(middle.rect.x >= mid.viewLeft);
    CHECK(middle.rect.x + middle.rect.w <= mid.viewRight);
    CHECK(tabBarScrollToTab(shown, 1, maxScroll) == 0);

    // Unknown ids and "no tab" keep the clamped current offset.
    CHECK(tabBarScrollToTab(shown, 999, 50) == 50);
    CHECK(tabBarScrollToTab(shown, 0, -5) == 0);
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
        // These rows do not fit at their preferred widths, so they scroll.
        CHECK(bar.contentWidth > viewportWidth(bar));
        for (const TabBarItem& item : bar.items) {
            // No tab collapses below the minimum; the row overflows instead.
            CHECK(item.rect.w >= kTabBarTabMinWidth);
            CHECK(item.rect.w <= kTabBarTabMaxWidth);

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
            // Every visible part of a tab is clickable and reports the tab.
            if (!intersectsViewport(bar, item.rect)) continue;
            const int left = std::max(item.rect.x, bar.viewLeft);
            const int right = std::min(item.rect.x + item.rect.w,
                                       bar.viewRight);
            if (right - left < 2) continue;
            const TabBarHitResult hit =
                hitTestTabBar(bar, static_cast<float>(left + 1),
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

    // Overflow keeps every tab at its minimum width, so the label area always
    // has room for a cell and the close reserve never overlaps it.
    const TabBarOverlay overflow =
        layoutTabBar(600, 30, 8, 18, makeTabs(20), 0, 0, false, false);
    for (const TabBarItem& item : overflow.items) {
        CHECK(item.rect.w >= kTabBarTabMinWidth);
        CHECK(item.textRect.x >= item.rect.x);
        CHECK(item.textRect.x + item.textRect.w <=
              item.rect.x + item.rect.w);
        CHECK(item.textRect.w >= 8);
        if (item.closeRect.w > 0) {
            CHECK(item.textRect.x + item.textRect.w <= item.closeRect.x);
        } else {
            CHECK(item.closeRect.h == 0);
        }
    }

    // A window narrower than one tab clamps a tab to the viewport rather than
    // inventing a wider strip; the visible tab still keeps a label cell.
    const TabBarOverlay tiny =
        layoutTabBar(100, 30, 8, 18, makeTabs(30), 0, 0, false, false);
    CHECK(!tiny.items.empty());
    CHECK(tiny.items[0].rect.w > 0);
    CHECK(tiny.items[0].rect.w <= viewportWidth(tiny));
    CHECK(tiny.items[0].textRect.w >= 8);
}

// Animation frames rebuild the strip in place: the overlay must keep its item
// vector capacity and item buffers instead of reallocating every frame.
void testLayoutIntoReusesStorage() {
    const std::vector<TabInfo> tabs = makeTabs(6);
    TabBarOverlay bar;
    layoutTabBarInto(bar, 900, 30, 8, 18, tabs, 0, 0, false, false);
    CHECK(bar.items.size() == tabs.size());
    const TabBarItem* firstData = bar.items.data();
    const size_t capacity = bar.items.capacity();
    CHECK(capacity >= tabs.size());
    const std::string firstTitle = bar.items[0].title;

    layoutTabBarInto(bar, 900, 30, 8, 18, tabs, 1, 1, true, false);
    CHECK(bar.items.size() == tabs.size());
    CHECK(bar.items.data() == firstData);
    CHECK(bar.items.capacity() == capacity);
    CHECK(bar.items[0].title == firstTitle);

    // A hidden strip still clears the visible rows but keeps the storage.
    layoutTabBarInto(bar, 900, 0, 8, 18, tabs, 0, 0, false, false);
    CHECK(bar.items.empty());
    CHECK(bar.items.capacity() == capacity);
}

}  // namespace

int main() {
    testTextWidth();
    testHeight();
    testMoveItem();
    testSingleTab();
    testHoveredClose();
    testOverflowScrolls();
    testScrollOffsetsShiftContent();
    testHitTestClipsToViewport();
    testActiveTabReveal();
    testZeroWidth();
    testConfiguredHeightsStayInsideBar();
    testNarrowWindowsKeepIconsApart();
    testManyTabsStayClickable();
    testEllipsisRoomGeometry();
    testLayoutIntoReusesStorage();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d tabbar check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("tabbar: all checks passed\n");
    return 0;
}
