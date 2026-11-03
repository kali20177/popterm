// Tab strip layout: widths, truncation and hit-testing. No SDL needed.
#include <cstdio>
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

}  // namespace

int main() {
    testTextWidth();
    testHeight();
    testSingleTab();
    testHoveredClose();
    testOverflowCompresses();
    testZeroWidth();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d tabbar check(s) failed\n", gFailures);
        return 1;
    }
    std::printf("tabbar: all checks passed\n");
    return 0;
}
