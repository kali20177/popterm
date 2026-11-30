// The context menu's single source of truth: row order, localized labels,
// the action each row fires and its enablement rule. InputRouter maps a row
// to its action, App builds the labels and the enabled mask, and the tests
// pin the row order, so the painted panel and the click path cannot drift.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>

#include "app/InputRouter.h"
#include "core/Types.h"

namespace pt {

// How a row decides whether it accepts a click. App evaluates these against
// the active tab and the current window size.
enum class MenuEnableRule : uint8_t {
    Always,        // Paste, New Tab, Settings
    Selection,     // Copy: needs a selection
    SplitRight,    // needs a tab + splitPreview(..., Columns) ok
    SplitDown,     // needs a tab + splitPreview(..., Rows) ok
    Session,       // Close Pane, Clear Screen, Zoom Pane: tab + session
};

struct MenuEntry {
    MenuItem item;
    InputActionType action;
    MenuEnableRule enable;
    const char* labelEn;
    const char* labelZh;
};

inline constexpr std::array<MenuEntry, kMenuItemCount> kMenuEntries = {{
    {MenuItem::Copy, InputActionType::MenuCopy, MenuEnableRule::Selection,
     "Copy", "复制"},
    {MenuItem::Paste, InputActionType::MenuPaste, MenuEnableRule::Always,
     "Paste", "粘贴"},
    {MenuItem::NewTab, InputActionType::MenuNewTab, MenuEnableRule::Always,
     "New Tab", "新建标签页"},
    {MenuItem::SplitRight, InputActionType::MenuSplitRight,
     MenuEnableRule::SplitRight, "Split Right", "向右分屏"},
    {MenuItem::SplitDown, InputActionType::MenuSplitDown,
     MenuEnableRule::SplitDown, "Split Down", "向下分屏"},
    {MenuItem::ClosePane, InputActionType::MenuClosePane,
     MenuEnableRule::Session, "Close Pane", "关闭窗格"},
    {MenuItem::ClearScreen, InputActionType::MenuClearScreen,
     MenuEnableRule::Session, "Clear Screen", "清屏"},
    {MenuItem::TogglePaneZoom, InputActionType::MenuTogglePaneZoom,
     MenuEnableRule::Session, "Zoom Pane", "放大窗格"},
    {MenuItem::Settings, InputActionType::MenuSettings,
     MenuEnableRule::Always, "Settings", "设置"},
}};

static_assert(std::size(kMenuEntries) == kMenuItemCount);

}  // namespace pt
