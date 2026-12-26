// macOS tray backend: one NSStatusItem in the menu bar with a small menu.
//
// The item is created lazily so createPlatform() stays safe even if it runs
// before NSApplication exists; every AppKit call happens on the main thread
// (the App creates the platform and pumps its event loop there). Menu actions
// are delivered by the main run loop that SDL already pumps, so pollEvents()
// has nothing to drain.
//
// Title text ("popterm") is used instead of a template image: the project has
// no bundled icon, and adding an asset just for the menu bar would add a
// packaging dependency for no functional gain.

#include <Cocoa/Cocoa.h>

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "core/Log.h"
#include "platform/IPlatform.h"
#include "platform/macos/MacTray.h"

// NSMenuItem.target is assign, so MacTray keeps the only strong reference to
// this object. setActions() rewrites the std::function members; cleanup()
// installs empty functions before anything is torn down.
//
// Objective-C declarations must live at global scope, hence this target sits
// outside namespace pt.
@interface PoptermTrayTarget : NSObject {
  @public
    std::function<void()> toggle;
    std::function<void()> settings;
    std::function<void()> checkUpdate;
    std::function<void()> quit;
}
- (void)onToggle:(id)sender;
- (void)onSettings:(id)sender;
- (void)onCheckUpdate:(id)sender;
- (void)onQuit:(id)sender;
@end

@implementation PoptermTrayTarget
- (void)onToggle:(id)sender {
    (void)sender;
    if (toggle) toggle();
}
- (void)onSettings:(id)sender {
    (void)sender;
    if (settings) settings();
}
- (void)onCheckUpdate:(id)sender {
    (void)sender;
    if (checkUpdate) checkUpdate();
}
- (void)onQuit:(id)sender {
    (void)sender;
    if (quit) quit();
}
@end

namespace pt {
namespace {

NSString* toNSString(std::string_view text) {
    if (text.empty()) return @"";
    NSString* value = [[NSString alloc] initWithBytes:text.data()
                                              length:text.size()
                                            encoding:NSUTF8StringEncoding];
    return value ? [value autorelease] : @"";
}

NSMenuItem* makeItem(NSString* title, SEL action, PoptermTrayTarget* target) {
    NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title
                                                  action:action
                                           keyEquivalent:@""];
    item.target = target;
    item.enabled = YES;
    return [item autorelease];
}

class MacTray final : public ITray {
public:
    MacTray() { target_ = [[PoptermTrayTarget alloc] init]; }

    ~MacTray() override {
        // Break the App callbacks first: a menu action that somehow fires
        // during teardown must not reach a half-destroyed App.
        if (target_) {
            target_->toggle = nullptr;
            target_->settings = nullptr;
            target_->checkUpdate = nullptr;
            target_->quit = nullptr;
        }
        if (item_ != nil && [NSThread isMainThread]) {
            [[NSStatusBar systemStatusBar] removeStatusItem:item_];
            [item_ release];
            item_ = nil;
            updateItem_ = nil;
        } else if (item_ != nil) {
            logError("tray: MacTray destroyed off the main thread; the status "
                     "item cannot be removed safely");
        }
        [target_ release];
        target_ = nil;
    }

    void setActions(TrayActions actions) override {
        actions_ = std::move(actions);
        if (!target_) return;
        target_->toggle = actions_.toggle;
        target_->settings = actions_.settings;
        target_->checkUpdate = actions_.checkUpdate;
        target_->quit = actions_.quit;
    }

    void setTooltip(std::string_view text) override {
        tooltip_.assign(text);
        if (item_ == nil) return;
        // setupTray() may run outside SDL's event-pump pool; keep the
        // autoreleased NSString from outliving this call.
        @autoreleasepool {
            item_.button.toolTip =
                tooltip_.empty() ? nil : toNSString(tooltip_);
        }
    }

    void setTitle(std::string_view text) override {
        title_.assign(text);
        if (item_ == nil) return;
        @autoreleasepool {
            item_.button.title = toNSString(title_);
        }
    }

    void setUpdateAvailable(std::string_view version) override {
        updateVersion_.assign(version);
        if (updateItem_ == nil) return;
        @autoreleasepool {
            updateItem_.title = updateTitle();
        }
    }

    void setVisible(bool visible) override {
        visible_ = visible;
        if (!visible) {
            if (item_ != nil) item_.visible = NO;
            return;
        }
        ensureStatusItem();
        if (item_ != nil) item_.visible = YES;
    }

    // Menu actions are delivered by the main run loop, not queued by the
    // backend; the seam exists for backends that need a pump (Linux D-Bus).
    void pollEvents() override {}

private:
    NSString* updateTitle() const {
        if (updateVersion_.empty()) return @"Check for Updates…";
        return [NSString
            stringWithFormat:@"Update Available: %@…",
                             toNSString(updateVersion_)];
    }

    void ensureStatusItem() {
        if (item_ != nil) return;
        if (![NSThread isMainThread]) {
            logError("tray: NSStatusItem must be created on the main thread");
            return;
        }
        if (NSApp == nil) {
            // createPlatform() normally runs after SDL_Init (which creates
            // NSApplication); a later setVisible() retries if it did not.
            logWarn("tray: NSApplication does not exist yet; deferring the "
                    "status item");
            return;
        }

        // setupTray() may run outside SDL's event-pump pool: the status item
        // and menu are retained by AppKit, the temporary strings are not.
        @autoreleasepool {
            NSStatusItem* item = [[NSStatusBar systemStatusBar]
                statusItemWithLength:NSVariableStatusItemLength];
            if (item == nil) {
                logWarn("tray: NSStatusBar refused to create a status item");
                return;
            }

            item.button.title = toNSString(title_);
            if (!tooltip_.empty()) item.button.toolTip = toNSString(tooltip_);

            // A fixed English menu is deliberate: the entries are not worth
            // rebuilding on every language switch, and the tooltip carries the
            // localized description.
            NSMenu* menu = [[NSMenu alloc] initWithTitle:@"popterm"];
            menu.autoenablesItems = NO;
            [menu addItem:makeItem(@"Show/Hide popterm", @selector(onToggle:),
                                   target_)];
            [menu addItem:makeItem(@"Settings", @selector(onSettings:),
                                   target_)];
            NSMenuItem* updateItem =
                makeItem(updateTitle(), @selector(onCheckUpdate:), target_);
            [menu addItem:updateItem];
            [menu addItem:[NSMenuItem separatorItem]];
            [menu addItem:makeItem(@"Quit popterm", @selector(onQuit:),
                                   target_)];
            updateItem_ = updateItem;
            item.menu = menu;
            [menu release];

            item.visible = visible_ ? YES : NO;
            // statusItemWithLength: returns an autoreleased item that the
            // status bar does not keep alive on its own; hold it until
            // removeStatusItem: in the destructor.
            item_ = [item retain];
        }
        logInfo("tray: NSStatusItem ready (title '{}', 5 menu entries)",
                title_);
    }

    NSStatusItem* item_ = nil;  // retained in ensureStatusItem()
    NSMenuItem* updateItem_ = nil;  // owned by item_.menu
    PoptermTrayTarget* target_ = nil;  // strong (alloc/init, released above)
    TrayActions actions_{};
    std::string title_ = "popterm";
    std::string tooltip_;
    std::string updateVersion_;
    bool visible_ = true;
};

}  // namespace

std::unique_ptr<ITray> createMacTray() {
    return std::make_unique<MacTray>();
}

}  // namespace pt
