// macOS platform layer: Carbon global hotkeys, SDL screen geometry, app
// activation and user notifications.
//
// Hotkeys are registered through Carbon's RegisterEventHotKey. Carbon is
// formally deprecated but still supported, and it is the only public API that
// provides a system-wide hotkey without requiring the Accessibility permission
// that a CGEventTap would need.
//
// Everything that touches NSApplication (activation policy, activation) is a
// main-thread API. Carbon event handlers are dispatched from the main run loop,
// so callbacks always arrive on the main thread.

#include <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <UserNotifications/UserNotifications.h>
#include <SDL3/SDL.h>

#include <atomic>
#include <functional>
#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/Hotkey.h"
#include "core/Log.h"
#include "core/Types.h"
#include "core/WindowHitTest.h"
#include "platform/IPlatform.h"
#include "platform/PrimarySelection.h"
#include "platform/ProcessCwd.h"
#include "platform/macos/MacTray.h"

// Carbon's hotkey API and -[NSApplication activateIgnoringOtherApps:] are
// deprecated in current SDKs but fully functional; keep the build noise-free.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

// A borderless NSWindow only exposes AppKit's few-point native resize band, so
// dragging an edge is much harder than the settings panel's grip. This
// transparent overlay claims the outer band and resizes the window itself;
// outside the band hitTest: returns nil, so clicks/drags reach SDL unchanged.
static const CGFloat kPTPoptermResizeBand = 8.0;
static const CGFloat kPTPoptermResizeCorner = 14.0;

@interface PTPoptermResizeOverlay : NSView {
@private
    NSWindow* _hostWindow;  // not retained
    int _zone;
    NSPoint _startMouse;
    NSRect _startFrame;
}
- (instancetype)initWithFrame:(NSRect)frame window:(NSWindow*)window;
@end

@implementation PTPoptermResizeOverlay

- (instancetype)initWithFrame:(NSRect)frame window:(NSWindow*)window {
    self = [super initWithFrame:frame];
    if (self) {
        _hostWindow = window;
        self.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        self.wantsLayer = YES;
    }
    return self;
}

- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    (void)event;
    return YES;
}

// 0 = None, otherwise pt::WindowHitZone. Points arrive in this view's local
// coordinates (origin bottom-left); windowHitZone speaks top-left.
- (int)zoneAtPoint:(NSPoint)point {
    const NSSize size = self.bounds.size;
    const int x = static_cast<int>(point.x);
    const int y = static_cast<int>(size.height - point.y);
    return static_cast<int>(pt::windowHitZone(
        static_cast<int>(size.width), static_cast<int>(size.height), x, y,
        static_cast<int>(kPTPoptermResizeBand),
        static_cast<int>(kPTPoptermResizeCorner)));
}

- (NSView*)hitTest:(NSPoint)point {
    if (!_hostWindow) return nil;
    const NSPoint local = [self convertPoint:point fromView:self.superview];
    return [self zoneAtPoint:local] == 0 ? nil : self;
}

- (void)mouseDown:(NSEvent*)event {
    if (!_hostWindow) return;
    const NSPoint local = [self convertPoint:event.locationInWindow
                                     fromView:nil];
    _zone = [self zoneAtPoint:local];
    _startMouse = [NSEvent mouseLocation];
    _startFrame = _hostWindow.frame;
}

- (void)mouseDragged:(NSEvent*)event {
    (void)event;
    if (!_hostWindow || _zone == 0) return;
    const pt::WindowHitZone zone = static_cast<pt::WindowHitZone>(_zone);
    const bool left = zone == pt::WindowHitZone::Left ||
                      zone == pt::WindowHitZone::TopLeft ||
                      zone == pt::WindowHitZone::BottomLeft;
    const bool right = zone == pt::WindowHitZone::Right ||
                       zone == pt::WindowHitZone::TopRight ||
                       zone == pt::WindowHitZone::BottomRight;
    const bool top = zone == pt::WindowHitZone::Top ||
                     zone == pt::WindowHitZone::TopLeft ||
                     zone == pt::WindowHitZone::TopRight;
    const bool bottom = zone == pt::WindowHitZone::Bottom ||
                        zone == pt::WindowHitZone::BottomLeft ||
                        zone == pt::WindowHitZone::BottomRight;

    const NSPoint now = [NSEvent mouseLocation];
    const CGFloat dx = now.x - _startMouse.x;
    const CGFloat dy = now.y - _startMouse.y;

    NSRect frame = _startFrame;
    if (left) {
        frame.origin.x += dx;
        frame.size.width -= dx;
    }
    if (right) frame.size.width += dx;
    if (bottom) {
        frame.origin.y += dy;
        frame.size.height -= dy;
    }
    if (top) frame.size.height += dy;

    const NSSize minimum = _hostWindow.contentMinSize;
    const CGFloat minW = std::max<CGFloat>(1, minimum.width);
    const CGFloat minH = std::max<CGFloat>(1, minimum.height);
    if (frame.size.width < minW) {
        if (left) frame.origin.x = _startFrame.origin.x +
                                   _startFrame.size.width - minW;
        frame.size.width = minW;
    }
    if (frame.size.height < minH) {
        if (bottom) frame.origin.y = _startFrame.origin.y +
                                     _startFrame.size.height - minH;
        frame.size.height = minH;
    }
    [_hostWindow setFrame:frame display:YES];
}

- (void)mouseUp:(NSEvent*)event {
    (void)event;
    _zone = 0;
}

- (void)resetCursorRects {
    const NSRect b = self.bounds;
    const CGFloat band = kPTPoptermResizeBand;
    const CGFloat corner = kPTPoptermResizeCorner;
    [self addCursorRect:NSMakeRect(0, 0, band, b.size.height)
                 cursor:NSCursor.resizeLeftRightCursor];
    [self addCursorRect:NSMakeRect(b.size.width - band, 0, band, b.size.height)
                 cursor:NSCursor.resizeLeftRightCursor];
    [self addCursorRect:NSMakeRect(0, 0, b.size.width, band)
                 cursor:NSCursor.resizeUpDownCursor];
    [self addCursorRect:NSMakeRect(0, b.size.height - band, b.size.width, band)
                 cursor:NSCursor.resizeUpDownCursor];
    [self addCursorRect:NSMakeRect(0, 0, corner, corner)
                 cursor:NSCursor.crosshairCursor];
    [self addCursorRect:NSMakeRect(b.size.width - corner, 0, corner, corner)
                 cursor:NSCursor.crosshairCursor];
    [self addCursorRect:NSMakeRect(0, b.size.height - corner, corner, corner)
                 cursor:NSCursor.crosshairCursor];
    [self addCursorRect:NSMakeRect(b.size.width - corner,
                                   b.size.height - corner, corner, corner)
                 cursor:NSCursor.crosshairCursor];
}

@end

namespace pt {
namespace {

// ---------------------------------------------------------------------------
// Carbon global hotkeys
// ---------------------------------------------------------------------------

// Four-character signature for our EventHotKeyIDs: 'POPT'.
constexpr OSType kHotkeySignature = 0x504F5054;
constexpr UInt32 kNoVirtualKey = 0xFFFFFFFFu;

// Guarded by g_hotkeyMutex: the handler runs on the main thread, but the map
// is also touched from register/unregister and the guard costs nothing here.
std::mutex g_hotkeyMutex;
std::unordered_map<UInt32, std::function<void(std::string_view)>>
    g_hotkeyCallbacks;

// Installed once for the process lifetime (see createPlatform()).
EventHandlerRef g_hotkeyHandler = nullptr;
UInt32 g_nextHotkeyId = 1;

struct VirtualKey {
    SDL_Scancode scancode;
    UInt32 vkey;  // Carbon kVK_* / ANSI virtual key code
};

// SDL scancodes map 1:1 onto USB HID usage codes, which in turn line up with
// the physical ANSI key positions that Carbon expects. Going through the
// scancode (instead of the produced character) keeps "Super+`" bound to the
// key next to the 1 key on every layout.
constexpr VirtualKey kVirtualKeys[] = {
    {SDL_SCANCODE_A, 0x00},            {SDL_SCANCODE_S, 0x01},
    {SDL_SCANCODE_D, 0x02},            {SDL_SCANCODE_F, 0x03},
    {SDL_SCANCODE_H, 0x04},            {SDL_SCANCODE_G, 0x05},
    {SDL_SCANCODE_Z, 0x06},            {SDL_SCANCODE_X, 0x07},
    {SDL_SCANCODE_C, 0x08},            {SDL_SCANCODE_V, 0x09},
    {SDL_SCANCODE_B, 0x0B},            {SDL_SCANCODE_Q, 0x0C},
    {SDL_SCANCODE_W, 0x0D},            {SDL_SCANCODE_E, 0x0E},
    {SDL_SCANCODE_R, 0x0F},            {SDL_SCANCODE_Y, 0x10},
    {SDL_SCANCODE_T, 0x11},            {SDL_SCANCODE_1, 0x12},
    {SDL_SCANCODE_2, 0x13},            {SDL_SCANCODE_3, 0x14},
    {SDL_SCANCODE_4, 0x15},            {SDL_SCANCODE_6, 0x16},
    {SDL_SCANCODE_5, 0x17},            {SDL_SCANCODE_EQUALS, 0x18},
    {SDL_SCANCODE_9, 0x19},            {SDL_SCANCODE_7, 0x1A},
    {SDL_SCANCODE_MINUS, 0x1B},        {SDL_SCANCODE_8, 0x1C},
    {SDL_SCANCODE_0, 0x1D},            {SDL_SCANCODE_RIGHTBRACKET, 0x1E},
    {SDL_SCANCODE_O, 0x1F},            {SDL_SCANCODE_U, 0x20},
    {SDL_SCANCODE_LEFTBRACKET, 0x21},  {SDL_SCANCODE_I, 0x22},
    {SDL_SCANCODE_P, 0x23},            {SDL_SCANCODE_RETURN, 0x24},
    {SDL_SCANCODE_L, 0x25},            {SDL_SCANCODE_J, 0x26},
    {SDL_SCANCODE_APOSTROPHE, 0x27},   {SDL_SCANCODE_K, 0x28},
    {SDL_SCANCODE_SEMICOLON, 0x29},    {SDL_SCANCODE_BACKSLASH, 0x2A},
    {SDL_SCANCODE_COMMA, 0x2B},        {SDL_SCANCODE_SLASH, 0x2C},
    {SDL_SCANCODE_N, 0x2D},            {SDL_SCANCODE_M, 0x2E},
    {SDL_SCANCODE_PERIOD, 0x2F},       {SDL_SCANCODE_TAB, 0x30},
    {SDL_SCANCODE_SPACE, 0x31},        {SDL_SCANCODE_GRAVE, 0x32},
    {SDL_SCANCODE_BACKSPACE, 0x33},    {SDL_SCANCODE_ESCAPE, 0x35},
    {SDL_SCANCODE_F1, 0x7A},           {SDL_SCANCODE_F2, 0x78},
    {SDL_SCANCODE_F3, 0x63},           {SDL_SCANCODE_F4, 0x76},
    {SDL_SCANCODE_F5, 0x60},           {SDL_SCANCODE_F6, 0x61},
    {SDL_SCANCODE_F7, 0x62},           {SDL_SCANCODE_F8, 0x64},
    {SDL_SCANCODE_F9, 0x65},           {SDL_SCANCODE_F10, 0x6D},
    {SDL_SCANCODE_F11, 0x67},          {SDL_SCANCODE_F12, 0x6F},
    {SDL_SCANCODE_LEFT, 0x7B},         {SDL_SCANCODE_RIGHT, 0x7C},
    {SDL_SCANCODE_DOWN, 0x7D},         {SDL_SCANCODE_UP, 0x7E},
    {SDL_SCANCODE_HOME, 0x73},         {SDL_SCANCODE_END, 0x77},
    {SDL_SCANCODE_PAGEUP, 0x74},       {SDL_SCANCODE_PAGEDOWN, 0x79},
    {SDL_SCANCODE_DELETE, 0x75},       // kVK_ForwardDelete
    {SDL_SCANCODE_INSERT, 0x72},       // kVK_Help
    {SDL_SCANCODE_PRINTSCREEN, 0x69},  // kVK_F13
};

UInt32 virtualKeyForScancode(SDL_Scancode scancode) {
    for (const VirtualKey& entry : kVirtualKeys) {
        if (entry.scancode == scancode) return entry.vkey;
    }
    return kNoVirtualKey;
}

UInt32 carbonModifiers(uint16_t mods) {
    UInt32 carbon = 0;
    if (mods & kModSuper) carbon |= cmdKey;      // 0x0100
    if (mods & kModShift) carbon |= shiftKey;    // 0x0200
    if (mods & kModAlt) carbon |= optionKey;     // 0x0800
    if (mods & kModCtrl) carbon |= controlKey;   // 0x1000
    return carbon;
}

OSStatus hotkeyEventHandler(EventHandlerCallRef /*nextHandler*/, EventRef event,
                            void* /*userData*/) {
    EventHotKeyID hotkeyId{};
    const OSStatus status = GetEventParameter(
        event, kEventParamDirectObject, typeEventHotKeyID, nullptr,
        sizeof(hotkeyId), nullptr, &hotkeyId);
    if (status != noErr || hotkeyId.signature != kHotkeySignature) {
        return eventNotHandledErr;
    }

    std::function<void(std::string_view)> callback;
    {
        std::lock_guard<std::mutex> lock(g_hotkeyMutex);
        auto it = g_hotkeyCallbacks.find(hotkeyId.id);
        if (it == g_hotkeyCallbacks.end()) return eventNotHandledErr;
        callback = it->second;
    }

    // Copy first, then invoke without the lock: the callback may unregister or
    // register hotkeys itself.
    if (callback) callback({});
    return noErr;
}

bool installHotkeyHandler() {
    if (g_hotkeyHandler != nullptr) return true;

    const EventTypeSpec eventType = {kEventClassKeyboard, kEventHotKeyPressed};
    const OSStatus status = InstallEventHandler(
        GetApplicationEventTarget(), &hotkeyEventHandler, 1, &eventType,
        nullptr, &g_hotkeyHandler);
    if (status != noErr) {
        g_hotkeyHandler = nullptr;
        logError("platform: InstallEventHandler failed (OSStatus {})",
                 static_cast<int>(status));
        return false;
    }
    return true;
}

class MacHotkey final : public IHotkey {
public:
    MacHotkey() = default;
    ~MacHotkey() override { unregister(); }

    bool registerHotkey(const HotkeySpec& spec,
                        std::function<void(std::string_view)> cb,
                        std::string* err) override;
    void unregister() override;
    bool isRegistered() const override;

private:
    struct Entry {
        EventHotKeyRef ref = nullptr;
        UInt32 id = 0;
    };

    std::vector<Entry> entries_;
};

bool MacHotkey::isRegistered() const { return !entries_.empty(); }

bool MacHotkey::registerHotkey(const HotkeySpec& spec,
                               std::function<void(std::string_view)> cb,
                               std::string* err) {
    if (![NSThread isMainThread]) {
        const std::string message =
            "hotkeys must be registered on the main thread";
        if (err) *err = message;
        logError("platform: {}", message);
        return false;
    }

    if (!installHotkeyHandler()) {
        if (err) *err = "failed to install the Carbon hotkey handler";
        return false;
    }

    // SDL_GetScancodeFromKey also reports the modifiers needed to produce the
    // key (e.g. SDLK_PLUS resolves to the '=' key plus shift).
    SDL_Keymod modstate = SDL_KMOD_NONE;
    const SDL_Scancode scancode =
        SDL_GetScancodeFromKey(static_cast<SDL_Keycode>(spec.key), &modstate);
    const UInt32 vkey = virtualKeyForScancode(scancode);
    if (scancode == SDL_SCANCODE_UNKNOWN || vkey == kNoVirtualKey) {
        const std::string message =
            "unsupported key for a macOS global hotkey: " + spec.text;
        if (err) *err = message;
        logWarn("platform: {}", message);
        return false;
    }

    UInt32 mods = carbonModifiers(spec.mods);
    if ((modstate & SDL_KMOD_SHIFT) != 0 && (mods & shiftKey) == 0) {
        // Shifted symbols such as "+" live on an unshifted physical key.
        mods |= shiftKey;
    }
    if (mods == 0) {
        logWarn("platform: hotkey {} has no modifiers; the key will be "
                "consumed system-wide",
                spec.text);
    }

    const UInt32 id = g_nextHotkeyId++;
    const EventHotKeyID hotkeyId = {kHotkeySignature, id};
    EventHotKeyRef ref = nullptr;
    const OSStatus status = RegisterEventHotKey(vkey, mods, hotkeyId,
                                                GetApplicationEventTarget(), 0,
                                                &ref);
    if (status != noErr || ref == nullptr) {
        const std::string message =
            "RegisterEventHotKey failed for " + spec.text + " (OSStatus " +
            std::to_string(static_cast<int>(status)) + ")";
        if (err) *err = message;
        logError("platform: {}", message);
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(g_hotkeyMutex);
        g_hotkeyCallbacks[id] = std::move(cb);
    }
    entries_.push_back(Entry{ref, id});

    logInfo("platform: registered hotkey {} (vkey 0x{:02X}, mods 0x{:04X})",
            spec.text, static_cast<unsigned>(vkey),
            static_cast<unsigned>(mods));
    return true;
}

void MacHotkey::unregister() {
    if (entries_.empty()) return;
    if (![NSThread isMainThread]) {
        logError("platform: hotkeys must be unregistered on the main thread");
        return;
    }

    for (const Entry& entry : entries_) {
        if (entry.ref != nullptr) UnregisterEventHotKey(entry.ref);
        std::lock_guard<std::mutex> lock(g_hotkeyMutex);
        g_hotkeyCallbacks.erase(entry.id);
    }
    entries_.clear();

    // The Carbon event handler stays installed for the process lifetime: it is
    // a no-op without registered IDs, and removing/reinstalling it around
    // config reloads would only add a race with event dispatch.
}

// ---------------------------------------------------------------------------
// Screen geometry and application activation
// ---------------------------------------------------------------------------

bool g_activationPolicyApplied = false;

void ensureActivationPolicy() {
    if (g_activationPolicyApplied) return;
    if (![NSThread isMainThread]) {
        logError("platform: the activation policy must be set on the main "
                 "thread");
        return;
    }

    // Do not create NSApplication here: SDL does that during SDL_Init and
    // expects to configure the app object itself. When createPlatform() runs
    // before SDL_Init, retry on the first call that runs afterwards (bounds or
    // activation). SDL_HINT_MAC_BACKGROUND_APP (set in createPlatform) keeps
    // SDL from forcing the Regular policy in the meantime; LSUIElement in
    // Info.plist makes the bundle start as an accessory app regardless.
    NSApplication* app = NSApp;
    if (app == nil) {
        logInfo("platform: NSApp not created yet; deferring the activation "
                "policy");
        return;
    }

    if (![app setActivationPolicy:NSApplicationActivationPolicyAccessory]) {
        // SDL_HINT_MAC_BACKGROUND_APP and LSUIElement already give the bundle
        // accessory behaviour, so a rejection here is not actionable.
        logInfo("platform: setActivationPolicy(Accessory) was not applied");
    }
    g_activationPolicyApplied = true;
}

Rect queryActiveScreenUsableBounds() {
    ensureActivationPolicy();

    float mouseX = 0.0f;
    float mouseY = 0.0f;
    SDL_GetGlobalMouseState(&mouseX, &mouseY);

    const SDL_Point point = {static_cast<int>(mouseX), static_cast<int>(mouseY)};
    SDL_DisplayID display = SDL_GetDisplayForPoint(&point);
    if (display == 0) display = SDL_GetPrimaryDisplay();
    if (display == 0) {
        logWarn("platform: no display available for usable bounds");
        return Rect{};
    }

    SDL_Rect bounds{};
    if (!SDL_GetDisplayUsableBounds(display, &bounds)) {
        logWarn("platform: SDL_GetDisplayUsableBounds failed: {}",
                SDL_GetError());
        return Rect{};
    }
    // SDL coordinates share their origin with SDL_SetWindowPosition, which is
    // what the window controller uses.
    return Rect{bounds.x, bounds.y, bounds.w, bounds.h};
}

void activateApplication() {
    ensureActivationPolicy();

    if (![NSThread isMainThread]) {
        logError("platform: activateApp must be called on the main thread");
        return;
    }
    if (NSApp == nil) {
        logWarn("platform: activateApp called before NSApplication exists");
        return;
    }
    [NSApp activateIgnoringOtherApps:YES];
}

// ---------------------------------------------------------------------------
// Desktop notifications
// ---------------------------------------------------------------------------

// UNUserNotificationCenter is asynchronous by design: authorization is only
// granted through a completion handler, and a submitted request is queued
// rather than shown. notify() therefore never waits for the user. It reports
// false until the answer is known -- the app flashes the window meanwhile --
// and true once the request was handed to the system.
std::atomic<bool> g_notificationSettingsKnown{false};
std::atomic<bool> g_notificationAuthorized{false};
std::atomic<bool> g_notificationAuthorizationRequested{false};
std::atomic<bool> g_notificationSettingsQueried{false};

// One UTF-8 field as an NSString, or nil when the bytes are not valid UTF-8.
// The engine truncates on a codepoint boundary, but a program can still send
// junk; the caller turns nil into the window-flash fallback.
NSString* notificationString(std::string_view text) {
    if (text.empty()) return @"";
    return [[[NSString alloc] initWithBytes:text.data()
                                     length:text.size()
                                   encoding:NSUTF8StringEncoding] autorelease];
}

// Reads the current authorization status without prompting, once per process.
// createPlatform() calls this at startup, long before the first OSC 9, so a
// grant from an earlier run lets the first notification submit directly.
void queryNotificationAuthorization() {
    if (g_notificationSettingsQueried.exchange(true)) return;
    if ([NSBundle mainBundle].bundleIdentifier == nil) return;

    [[UNUserNotificationCenter currentNotificationCenter]
        getNotificationSettingsWithCompletionHandler:^(
            UNNotificationSettings* settings) {
            const UNAuthorizationStatus status = settings.authorizationStatus;
            if (status == UNAuthorizationStatusAuthorized ||
                status == UNAuthorizationStatusProvisional) {
                g_notificationAuthorized.store(true);
            }
            g_notificationSettingsKnown.store(true);
        }];
}

// Asks once per process, on the first notification that would have been shown.
// A denial is final for this run; the authorization state is re-read only on
// the next launch. The completion handler runs on a private queue, hence the
// atomics.
void requestNotificationAuthorization() {
    if (g_notificationAuthorizationRequested.exchange(true)) return;

    UNUserNotificationCenter* center =
        [UNUserNotificationCenter currentNotificationCenter];
    const UNAuthorizationOptions options =
        UNAuthorizationOptionAlert | UNAuthorizationOptionSound;
    [center requestAuthorizationWithOptions:options
                          completionHandler:^(BOOL granted, NSError* error) {
        g_notificationAuthorized.store(granted ? true : false);
        g_notificationSettingsKnown.store(true);
        if (error != nil) {
            const char* message = error.localizedDescription.UTF8String;
            logWarn("platform: notification authorization failed: {}",
                    message ? message : "unknown error");
        } else if (!granted) {
            logInfo("platform: notification permission not granted; the "
                    "window flash stays the fallback");
        }
    }];
}

bool postNotification(std::string_view title, std::string_view body) {
    // UNUserNotificationCenter requires an app bundle with a bundle identifier
    // and a signature macOS accepts. A bare executable has no identity, and a
    // linker/ad-hoc signed development build is refused with UNErrorDomain
    // error 1 (notificationsNotAllowed) even though the bundle is valid; only
    // a properly signed bundle can request authorization (see
    // docs/limitations.md). The caller falls back to the window flash.
    if ([NSBundle mainBundle].bundleIdentifier == nil) return false;
    if (title.empty() && body.empty()) return false;

    if (!g_notificationAuthorized.load()) {
        if (g_notificationSettingsKnown.load()) {
            // Undecided or denied: asking is a no-op once it was denied.
            requestNotificationAuthorization();
        } else {
            // The startup query missed (for example an unbundled launch that
            // acquired an identity later); retry it rather than prompting.
            queryNotificationAuthorization();
        }
        return false;  // fall back to the flash for this notification
    }

    @autoreleasepool {
        NSString* titleText = notificationString(title);
        NSString* bodyText = notificationString(body);
        if (titleText == nil || bodyText == nil) return false;

        UNMutableNotificationContent* content =
            [[UNMutableNotificationContent alloc] init];
        if (!title.empty()) content.title = titleText;
        content.body = bodyText;
        content.sound = nil;  // silent: terminal output can already be noisy

        UNNotificationRequest* request = [UNNotificationRequest
            requestWithIdentifier:[[NSUUID UUID] UUIDString]
                          content:content
                          trigger:nil];  // nil delivers immediately
        [content release];

        UNUserNotificationCenter* center =
            [UNUserNotificationCenter currentNotificationCenter];
        [center addNotificationRequest:request
                 withCompletionHandler:^(NSError* error) {
            if (error != nil) {
                const char* message = error.localizedDescription.UTF8String;
                logWarn("platform: notification delivery failed: {}",
                        message ? message : "unknown error");
            }
        }];
    }
    return true;
}

// ---------------------------------------------------------------------------
// IPlatform implementation
// ---------------------------------------------------------------------------

class MacPlatform final : public IPlatform {
public:
    MacPlatform() = default;

    PlatformCapabilities capabilities() const override {
        return PlatformCapabilities{.hotkey = true,
                                    .screenBounds = true,
                                    .activateApp = true,
                                    // Carbon hotkeys arrive through the main
                                    // run loop; pollEvents() has nothing extra
                                    // to pump but the seam is present.
                                    .pollEvents = true,
                                    .windowChrome = true,
                                    .audibleBell = true,
                                    // NSStatusItem in the menu bar (MacTray).
                                    .tray = true,
                                    // UNUserNotificationCenter; the user's
                                    // permission is checked per call.
                                    .notifications = true,
                                    // AppKit positions the panel itself and
                                    // supports always-on-top. layerShell/
                                    // globalShortcutsPortal/xdgActivation
                                    // stay at their false defaults
                                    // (Wayland-only concepts).
                                    .nativePlacement = true,
                                    .alwaysOnTop = true};
    }

    IHotkey* hotkey() override { return &hotkey_; }

    Rect activeScreenUsableBounds() override {
        return queryActiveScreenUsableBounds();
    }

    void activateApp() override { activateApplication(); }

    // Carbon hotkeys are delivered by the main run loop that SDL already
    // pumps; no dedicated event source to poll.
    void pollEvents() override {}

    void applyWindowChrome(SDL_Window* window, int radius,
                           bool shadow) override {
        // SDL does not expose borderless-window chrome, so reach the NSWindow
        // and clip its content layer to make the corners actually transparent.
        if (!window) return;
        SDL_PropertiesID props = SDL_GetWindowProperties(window);
        NSWindow* ns = (NSWindow*)SDL_GetPointerProperty(
            props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
        if (!ns) return;

        ns.hasShadow = shadow ? YES : NO;
        NSView* view = ns.contentView;
        if (!view) return;
        view.wantsLayer = YES;
        view.layer.cornerRadius = radius > 0 ? radius : 0.0;
        view.layer.masksToBounds = radius > 0;
        // Keep the window non-opaque even without rounded corners: the wipe
        // animation clears to transparent and reveals the desktop, which needs
        // a transparent window surface. Ordinary frames still paint an opaque
        // background over the whole window.
        ns.opaque = NO;
        ns.backgroundColor = [NSColor clearColor];

        // Widen the edge resize band (see PTPoptermResizeOverlay above).
        PTPoptermResizeOverlay* overlay = nil;
        for (NSView* child in view.subviews) {
            if ([child isKindOfClass:[PTPoptermResizeOverlay class]]) {
                overlay = (PTPoptermResizeOverlay*)child;
                break;
            }
        }
        if (!overlay) {
            overlay = [[PTPoptermResizeOverlay alloc]
                initWithFrame:view.bounds
                       window:ns];
            [view addSubview:overlay];
            [overlay release];
        }
    }

    bool beep() override {
        NSBeep();
        return true;
    }

    bool notify(std::string_view title, std::string_view body) override {
        return postNotification(title, body);
    }

    std::string processCwd(int pid) override {
        return processWorkingDirectory(pid);
    }

    ITray* tray() override { return tray_.get(); }

private:
    MacHotkey hotkey_;
    std::unique_ptr<ITray> tray_ = createMacTray();
};

}  // namespace

std::unique_ptr<IPlatform> createPlatform() {
    // Keep SDL from switching the app to NSApplicationActivationPolicyRegular
    // when it creates NSApplication. Only effective when this runs before
    // SDL_Init(), which is why the policy is also applied/retried lazily.
    SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");

    ensureActivationPolicy();
    installHotkeyHandler();
    queryNotificationAuthorization();

    return std::make_unique<MacPlatform>();
}

bool platformPrimarySelectionAvailable(SDL_Window* /*window*/) {
    // AppKit has only the clipboard, never an X11-style primary selection.
    return false;
}

}  // namespace pt
