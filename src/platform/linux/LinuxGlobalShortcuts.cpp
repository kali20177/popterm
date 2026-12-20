// Wayland global hotkeys through org.freedesktop.portal.GlobalShortcuts.
//
// The portal protocol is asynchronous and request/signal based:
//
//   1. CreateSession(a{sv}) -> request handle; Response(u, a{sv}) carries
//      session_handle.
//   2. BindShortcuts(o session, a(sa{sv}), s parent, a{sv}) -> request handle;
//      Response(u, a{sv}) reports the outcome. The desktop may show a
//      one-time confirmation dialog before answering.
//   3. Activated(o session, s shortcut_id, t timestamp, a{sv}).
//
// libdbus is used on a private session-bus connection. Messages are drained
// from IPlatform::pollEvents() on the main thread, so callback invocation never
// races the frame loop. Without libdbus-1 at configure time the backend
// compiles to a no-op and capabilities().globalShortcutsPortal stays false.

#include "platform/linux/LinuxGlobalShortcuts.h"

#include <SDL3/SDL.h>

#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#if defined(POPTERM_HAVE_DBUS)
#include <dbus/dbus.h>
#include <unistd.h>
#endif

#include "core/AppIdentity.h"
#include "core/Log.h"

namespace pt {
namespace {

bool portalKeyName(uint32_t key, std::string* out) {
    struct Named {
        uint32_t key;
        const char* name;
    };
    static constexpr Named kNamed[] = {
        {SDLK_ESCAPE, "Escape"},       {SDLK_RETURN, "Return"},
        {SDLK_TAB, "Tab"},             {SDLK_BACKSPACE, "BackSpace"},
        {SDLK_SPACE, "space"},         {SDLK_GRAVE, "grave"},
        {SDLK_MINUS, "minus"},         {SDLK_EQUALS, "equal"},
        {SDLK_PLUS, "plus"},           {SDLK_LEFTBRACKET, "bracketleft"},
        {SDLK_RIGHTBRACKET, "bracketright"},
        {SDLK_BACKSLASH, "backslash"}, {SDLK_SEMICOLON, "semicolon"},
        {SDLK_APOSTROPHE, "apostrophe"},
        {SDLK_COMMA, "comma"},         {SDLK_PERIOD, "period"},
        {SDLK_SLASH, "slash"},         {SDLK_UP, "Up"},
        {SDLK_DOWN, "Down"},           {SDLK_LEFT, "Left"},
        {SDLK_RIGHT, "Right"},         {SDLK_HOME, "Home"},
        {SDLK_END, "End"},             {SDLK_PAGEUP, "Page_Up"},
        {SDLK_PAGEDOWN, "Page_Down"},  {SDLK_INSERT, "Insert"},
        {SDLK_DELETE, "Delete"},       {SDLK_PRINTSCREEN, "Print"},
    };
    for (const Named& named : kNamed) {
        if (key == named.key) {
            *out = named.name;
            return true;
        }
    }
    if (key >= SDLK_A && key <= SDLK_Z) {
        out->assign(1, static_cast<char>('a' + (key - SDLK_A)));
        return true;
    }
    if (key >= SDLK_0 && key <= SDLK_9) {
        out->assign(1, static_cast<char>('0' + (key - SDLK_0)));
        return true;
    }
    if (key >= SDLK_F1 && key <= SDLK_F12) {
        *out = "F" + std::to_string(key - SDLK_F1 + 1);
        return true;
    }
    if (key >= SDLK_F13 && key <= SDLK_F24) {
        *out = "F" + std::to_string(13 + (key - SDLK_F13));
        return true;
    }
    return false;
}

void setError(std::string* err, std::string message) {
    if (err) *err = std::move(message);
}

#if defined(POPTERM_HAVE_DBUS)

int64_t steadyClockMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

constexpr char kPortalService[] = "org.freedesktop.portal.Desktop";
constexpr char kPortalPath[] = "/org/freedesktop/portal/desktop";
constexpr char kGlobalShortcutsInterface[] =
    "org.freedesktop.portal.GlobalShortcuts";
constexpr char kHostRegistryInterface[] =
    "org.freedesktop.host.portal.Registry";
constexpr char kRequestInterface[] = "org.freedesktop.portal.Request";
constexpr char kSessionInterface[] = "org.freedesktop.portal.Session";
constexpr char kShortcutId[] = "toggle";
constexpr char kShortcutDescription[] = "Show or hide popterm";
// Host apps launched outside an app-*.scope register kAppId (core/AppIdentity.h)
// before creating the portal session; it matches packaging/linux/popterm.desktop.

constexpr const char* kFallbackHint =
    "bind `popterm --toggle` in your desktop's keyboard shortcut settings "
    "(GNOME: Settings > Keyboard > Custom Shortcuts) or start with "
    "POPTERM_XWAYLAND=1";

constexpr const char* kResponseRule =
    "type='signal',interface='org.freedesktop.portal.Request',"
    "member='Response'";
constexpr const char* kActivatedRule =
    "type='signal',interface='org.freedesktop.portal.GlobalShortcuts',"
    "member='Activated'";

std::string sanitizeSender(std::string_view uniqueName) {
    if (!uniqueName.empty() && uniqueName.front() == ':') {
        uniqueName.remove_prefix(1);
    }
    std::string out;
    out.reserve(uniqueName.size());
    for (char c : uniqueName) {
        const unsigned char ch = static_cast<unsigned char>(c);
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    return out;
}

bool appendVariantString(DBusMessageIter* dict, const char* key,
                         const char* value) {
    DBusMessageIter entry;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry)) {
        return false;
    }
    bool ok = dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    if (ok) {
        DBusMessageIter variant;
        if (dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s",
                                             &variant)) {
            if (!dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING,
                                                &value)) {
                ok = false;
            }
            if (!dbus_message_iter_close_container(&entry, &variant)) {
                ok = false;
            }
        } else {
            ok = false;
        }
    }
    if (!dbus_message_iter_close_container(dict, &entry)) ok = false;
    return ok;
}

Result<void> addMatchRule(DBusConnection* connection, const char* rule) {
    DBusError error;
    dbus_error_init(&error);
    dbus_bus_add_match(connection, rule, &error);
    if (dbus_error_is_set(&error)) {
        std::string message =
            std::string("cannot subscribe to portal signals (") +
            (error.message ? error.message : "unknown error") + ")";
        dbus_error_free(&error);
        return fail(std::move(message));
    }
    return {};
}

std::optional<std::string> readSessionHandle(DBusMessageIter* results) {
    if (dbus_message_iter_get_arg_type(results) != DBUS_TYPE_ARRAY) {
        return std::nullopt;
    }
    DBusMessageIter array;
    dbus_message_iter_recurse(results, &array);
    while (dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&array, &entry);
        const char* key = nullptr;
        if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&entry, &key);
        }
        if (key != nullptr && std::strcmp(key, "session_handle") == 0 &&
            dbus_message_iter_next(&entry) &&
            dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
            DBusMessageIter value;
            dbus_message_iter_recurse(&entry, &value);
            const int type = dbus_message_iter_get_arg_type(&value);
            if (type == DBUS_TYPE_STRING || type == DBUS_TYPE_OBJECT_PATH) {
                const char* handle = nullptr;
                dbus_message_iter_get_basic(&value, &handle);
                if (handle != nullptr && *handle != '\0') {
                    return std::string(handle);
                }
            }
        }
        if (!dbus_message_iter_next(&array)) break;
    }
    return std::nullopt;
}

std::optional<std::string> readObjectPathArg(DBusMessageIter* args) {
    if (dbus_message_iter_get_arg_type(args) != DBUS_TYPE_OBJECT_PATH) {
        return std::nullopt;
    }
    const char* path = nullptr;
    dbus_message_iter_get_basic(args, &path);
    if (path == nullptr || *path == '\0') return std::nullopt;
    return std::string(path);
}

struct BoundShortcuts {
    bool present = false;
    bool hasToggle = false;
    bool hasUnexpected = false;
};

std::string readActivationToken(DBusMessageIter* options) {
    if (dbus_message_iter_get_arg_type(options) != DBUS_TYPE_ARRAY) return {};
    DBusMessageIter dict;
    dbus_message_iter_recurse(options, &dict);
    while (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&dict, &entry);
        const char* key = nullptr;
        if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&entry, &key);
        }
        if (key != nullptr && std::strcmp(key, "activation_token") == 0 &&
            dbus_message_iter_next(&entry) &&
            dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
            DBusMessageIter value;
            dbus_message_iter_recurse(&entry, &value);
            if (dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_STRING) {
                const char* token = nullptr;
                dbus_message_iter_get_basic(&value, &token);
                if (token != nullptr) return std::string(token);
            }
            return {};
        }
        if (!dbus_message_iter_next(&dict)) break;
    }
    return {};
}

BoundShortcuts readBoundShortcuts(DBusMessageIter* results) {
    BoundShortcuts out;
    if (dbus_message_iter_get_arg_type(results) != DBUS_TYPE_ARRAY) return out;
    DBusMessageIter dict;
    dbus_message_iter_recurse(results, &dict);
    while (dbus_message_iter_get_arg_type(&dict) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&dict, &entry);
        const char* key = nullptr;
        if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&entry, &key);
        }
        if (key != nullptr && std::strcmp(key, "shortcuts") == 0 &&
            dbus_message_iter_next(&entry) &&
            dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
            DBusMessageIter value;
            dbus_message_iter_recurse(&entry, &value);
            if (dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_ARRAY) {
                out.present = true;
                DBusMessageIter shortcuts;
                dbus_message_iter_recurse(&value, &shortcuts);
                while (dbus_message_iter_get_arg_type(&shortcuts) ==
                       DBUS_TYPE_STRUCT) {
                    DBusMessageIter shortcut;
                    dbus_message_iter_recurse(&shortcuts, &shortcut);
                    const char* id = nullptr;
                    if (dbus_message_iter_get_arg_type(&shortcut) ==
                        DBUS_TYPE_STRING) {
                        dbus_message_iter_get_basic(&shortcut, &id);
                    }
                    if (id != nullptr && std::strcmp(id, kShortcutId) == 0) {
                        out.hasToggle = true;
                    } else {
                        out.hasUnexpected = true;
                    }
                    if (!dbus_message_iter_next(&shortcuts)) break;
                }
                if (dbus_message_iter_get_arg_type(&shortcuts) !=
                    DBUS_TYPE_INVALID) {
                    out.hasUnexpected = true;
                }
            }
        }
        if (!dbus_message_iter_next(&dict)) break;
    }
    return out;
}

#endif  // defined(POPTERM_HAVE_DBUS)

}  // namespace

bool linuxGlobalShortcutsCompiledIn() {
#if defined(POPTERM_HAVE_DBUS)
    return true;
#else
    return false;
#endif
}

int64_t portalRetryDelayMs(int retryIndex) {
    static constexpr int64_t kDelays[] = {3000, 6000, 12000, 24000, 30000};
    constexpr int kCount = static_cast<int>(sizeof(kDelays) / sizeof(kDelays[0]));
    if (retryIndex < 0) retryIndex = 0;
    if (retryIndex >= kCount) return kDelays[kCount - 1];
    return kDelays[retryIndex];
}

Result<std::string> portalTriggerFromHotkey(const HotkeySpec& spec) {
    if (spec.key == 0) return fail("hotkey has no key");
    std::string key;
    if (!portalKeyName(spec.key, &key)) {
        const char* name = SDL_GetKeyName(spec.key);
        return fail("key '" + std::string(name ? name : "?") +
                    "' has no GlobalShortcuts portal accelerator");
    }

    std::string trigger;
    if (spec.mods & kModShift) trigger += "<Shift>";
    if (spec.mods & kModCtrl) trigger += "<Control>";
    if (spec.mods & kModAlt) trigger += "<Alt>";
    if (spec.mods & kModSuper) trigger += "<Super>";
    trigger += key;
    return trigger;
}

#if defined(POPTERM_HAVE_DBUS)

struct LinuxPortalHotkey::Impl {
    enum class Phase {
        Idle,
        CreatingSession,
        BindingShortcuts,
        Bound,
        WaitingRetry,
        Failed,
    };

    explicit Impl(std::function<int64_t()> clock)
        : clock_(std::move(clock)) {}

    ~Impl() { release(); }

    bool registerHotkey(const HotkeySpec& spec,
                        std::function<void(std::string_view)> cb,
                        std::string* err) {
        release();

        Result<std::string> trigger = portalTriggerFromHotkey(spec);
        if (!trigger) {
            setError(err, trigger.error().message);
            return false;
        }

        callback_ = std::move(cb);
        spec_ = spec;
        trigger_ = std::move(*trigger);
        attemptsMade_ = 0;
        maxAttempts_ = kPortalMaxAttempts;
        nextRetryAtMs_ = 0;

        Result<void> started = startAttempt();
        if (!started) {
            setError(err, started.error().message);
            release();
            return false;
        }
        return true;
    }

    void unregister() { release(); }

    bool active() const {
        return phase_ == Phase::CreatingSession ||
               phase_ == Phase::BindingShortcuts || phase_ == Phase::Bound;
    }

    PortalHotkeyStatus status() const {
        PortalHotkeyStatus out;
        out.attemptsMade = attemptsMade_;
        out.maxAttempts = maxAttempts_;
        switch (phase_) {
            case Phase::Idle: out.state = HotkeyState::Idle; break;
            case Phase::CreatingSession:
            case Phase::BindingShortcuts:
                out.state = HotkeyState::Pending;
                break;
            case Phase::Bound: out.state = HotkeyState::Bound; break;
            case Phase::WaitingRetry: out.state = HotkeyState::Retrying; break;
            case Phase::Failed: out.state = HotkeyState::Failed; break;
        }
        return out;
    }

    std::vector<int> eventFds() const {
        std::vector<int> fds;
        // WaitingRetry is driven by nextTimeoutMs(); poll() does not drain
        // the kept connection in that phase, so watching its fd would spin
        // the main loop while a message is pending or the bus is gone.
        if (phase_ == Phase::WaitingRetry) return fds;
        if (connection_ == nullptr ||
            !dbus_connection_get_is_connected(connection_)) {
            return fds;
        }
        int fd = -1;
        if (dbus_connection_get_unix_fd(connection_, &fd) && fd >= 0) {
            fds.push_back(fd);
        }
        return fds;
    }

    std::optional<int64_t> nextTimeoutMs() const {
        if (phase_ != Phase::WaitingRetry) return std::nullopt;
        const int64_t remaining = nextRetryAtMs_ - nowMs();
        return remaining > 0 ? remaining : 0;
    }

    void poll() {
        if (phase_ == Phase::WaitingRetry) {
            // A kept connection can still drop while the retry timer waits;
            // close it before the next attempt reconnects.
            if (connection_ != nullptr &&
                !dbus_connection_get_is_connected(connection_)) {
                closeTransport();
            }
            if (nowMs() >= nextRetryAtMs_) {
                logDebug("hotkey: retrying GlobalShortcuts registration "
                         "(attempt {}/{})",
                         attemptsMade_ + 1, kPortalMaxAttempts);
                if (auto started = startAttempt(); !started) {
                    scheduleRetry(started.error().message);
                    if (closeTransportPending_) {
                        closeTransportPending_ = false;
                        closeTransport();
                    }
                }
            }
            return;
        }
        if (connection_ == nullptr) return;
        if (!dbus_connection_get_is_connected(connection_)) {
            handleBusDisconnected();
            return;
        }
        if (!dbus_connection_read_write(connection_, 0)) {
            handleBusDisconnected();
            return;
        }
        while (dbus_connection_dispatch(connection_) ==
               DBUS_DISPATCH_DATA_REMAINS) {
        }
        // Closing the bus connection from inside a filter callback is not
        // safe; defer the teardown until dispatch has returned.
        if (closeTransportPending_) {
            closeTransportPending_ = false;
            closeTransport();
        }
    }

private:
    int64_t nowMs() const { return clock_ ? clock_() : steadyClockMs(); }

    // Starts one CreateSession attempt. Used both by registerHotkey() (where
    // a failure is synchronous and returned to the caller) and by the retry
    // timer (where a failure schedules the next bounded retry).
    Result<void> startAttempt() {
        if (attemptsMade_ >= kPortalMaxAttempts) {
            return fail("GlobalShortcuts portal retry limit reached");
        }
        ++attemptsMade_;

        Result<void> connected = ensureConnected();
        if (!connected) return fail(connected.error().message);

        const std::string createToken = nextToken("create");
        const std::string sessionToken = nextToken("session");
        createRequestPath_ = requestPathFor(createToken);
        createReplyPath_.clear();

        DBusMessage* message = dbus_message_new_method_call(
            kPortalService, kPortalPath, kGlobalShortcutsInterface,
            "CreateSession");
        if (message == nullptr) {
            return fail("cannot allocate the CreateSession message");
        }
        DBusMessageIter args;
        dbus_message_iter_init_append(message, &args);
        DBusMessageIter options;
        bool ok = dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY,
                                                   "{sv}", &options);
        if (ok) {
            bool entries =
                appendVariantString(&options, "handle_token",
                                    createToken.c_str()) &&
                appendVariantString(&options, "session_handle_token",
                                    sessionToken.c_str());
            if (!dbus_message_iter_close_container(&args, &options)) {
                entries = false;
            }
            ok = entries;
        }
        dbus_uint32_t serial = 0;
        if (ok) {
            ok = dbus_connection_send(connection_, message, &serial) != FALSE;
        }
        dbus_message_unref(message);
        if (!ok) {
            return fail("cannot send CreateSession to the GlobalShortcuts "
                        "portal");
        }
        createSerial_ = serial;
        phase_ = Phase::CreatingSession;
        dbus_connection_flush(connection_);
        logDebug("hotkey: GlobalShortcuts CreateSession requested for {} "
                 "(attempt {}/{})",
                 hotkeyToString(spec_).c_str(), attemptsMade_,
                 kPortalMaxAttempts);
        return {};
    }

    // Async failure path: keep the registration parameters and callback, close
    // the failed session, and either schedule the next bounded retry or report
    // Failed once the cycle is exhausted. Manual reload/register starts a new
    // cycle.
    void scheduleRetry(const std::string& message) {
        closeSession();
        createRequestPath_.clear();
        createReplyPath_.clear();
        bindRequestPath_.clear();
        bindReplyPath_.clear();
        createSerial_ = 0;
        bindSerial_ = 0;

        if (attemptsMade_ >= kPortalMaxAttempts) {
            phase_ = Phase::Failed;
            callback_ = nullptr;
            closeTransportPending_ = connection_ != nullptr;
            logWarn("hotkey: {}; giving up after {} attempts (run `popterm "
                    "--reload` to retry); {}",
                    message.c_str(), attemptsMade_, kFallbackHint);
            return;
        }

        const int64_t delayMs = portalRetryDelayMs(attemptsMade_ - 1);
        nextRetryAtMs_ = nowMs() + delayMs;
        phase_ = Phase::WaitingRetry;
        logWarn("hotkey: {}; retrying in {} ms (attempt {}/{})", message.c_str(),
                delayMs, attemptsMade_ + 1, kPortalMaxAttempts);
    }

    void handleBusDisconnected() {
        if (phase_ == Phase::Idle || phase_ == Phase::Failed) {
            closeTransport();
            return;
        }
        if (phase_ == Phase::WaitingRetry) {
            closeTransport();
            return;
        }
        closeTransport();
        scheduleRetry("session bus connection closed");
    }

    static DBusHandlerResult filterThunk(DBusConnection* /*connection*/,
                                         DBusMessage* message, void* data) {
        return static_cast<Impl*>(data)->handleMessage(message);
    }

    std::string nextToken(const char* kind) {
        ++tokenCounter_;
        return std::string("popterm_") + kind + "_" +
               std::to_string(static_cast<long long>(getpid())) + "_" +
               std::to_string(tokenCounter_);
    }

    std::string requestPathFor(const std::string& token) const {
        return std::string("/org/freedesktop/portal/desktop/request/") +
               sender_ + "/" + token;
    }

    void registerHostAppId() {
        DBusMessage* message = dbus_message_new_method_call(
            kPortalService, kPortalPath, kHostRegistryInterface, "Register");
        if (message == nullptr) return;
        DBusMessageIter args;
        dbus_message_iter_init_append(message, &args);
        const char* appId = kAppId;
        bool ok = dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING,
                                                 &appId);
        DBusMessageIter options;
        if (ok) {
            ok = dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY,
                                                  "{sv}", &options);
        }
        if (ok && !dbus_message_iter_close_container(&args, &options)) {
            ok = false;
        }
        if (ok) {
            // The registry has no reply; ordering on this connection makes
            // the following CreateSession see the registered app id.
            dbus_message_set_no_reply(message, TRUE);
            dbus_connection_send(connection_, message, nullptr);
        }
        dbus_message_unref(message);
    }

    Result<void> ensureConnected() {
        if (connection_ != nullptr) {
            // Drain pending reads so a kept connection that lost the bus while
            // the retry timer waited is detected before the next attempt.
            if (dbus_connection_get_is_connected(connection_) &&
                dbus_connection_read_write(connection_, 0) &&
                dbus_connection_get_is_connected(connection_)) {
                return {};
            }
            closeTransport();
        }

        // libdbus is thread-aware; initialize its locks once before the first
        // connection, like LinuxTray.cpp does. All calls stay on the main
        // thread.
        static const dbus_bool_t threadsReady = dbus_threads_init_default();
        (void)threadsReady;

        DBusError error;
        dbus_error_init(&error);
        connection_ = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
        if (connection_ == nullptr) {
            std::string message =
                std::string("cannot connect to the session bus (") +
                (error.message ? error.message : "unknown error") + ")";
            dbus_error_free(&error);
            return fail(std::move(message));
        }
        dbus_connection_set_exit_on_disconnect(connection_, FALSE);

        if (dbus_bus_get_unique_name(connection_) == nullptr &&
            !dbus_bus_register(connection_, &error)) {
            std::string message =
                std::string("cannot register on the session bus (") +
                (error.message ? error.message : "unknown error") + ")";
            dbus_error_free(&error);
            closeTransport();
            return fail(std::move(message));
        }
        const char* unique = dbus_bus_get_unique_name(connection_);
        if (unique == nullptr || *unique == '\0') {
            closeTransport();
            return fail("session bus did not assign a unique name");
        }
        sender_ = sanitizeSender(unique);

        if (dbus_connection_add_filter(connection_, &Impl::filterThunk, this,
                                       nullptr) == FALSE) {
            closeTransport();
            return fail("cannot install the GlobalShortcuts portal filter");
        }
        filterInstalled_ = true;
        Result<void> responseRule = addMatchRule(connection_, kResponseRule);
        if (!responseRule) {
            std::string message = responseRule.error().message;
            closeTransport();
            return fail(std::move(message));
        }
        Result<void> activatedRule = addMatchRule(connection_, kActivatedRule);
        if (!activatedRule) {
            std::string message = activatedRule.error().message;
            closeTransport();
            return fail(std::move(message));
        }
        registerHostAppId();
        return {};
    }

    void closeSession() {
        if (connection_ == nullptr || sessionPath_.empty()) {
            sessionPath_.clear();
            return;
        }
        if (dbus_connection_get_is_connected(connection_)) {
            DBusMessage* message = dbus_message_new_method_call(
                kPortalService, sessionPath_.c_str(), kSessionInterface,
                "Close");
            if (message != nullptr) {
                dbus_message_set_no_reply(message, TRUE);
                dbus_connection_send(connection_, message, nullptr);
                dbus_message_unref(message);
            }
        }
        sessionPath_.clear();
    }

    // Closes the bus connection and session without touching the pending
    // registration parameters/callback (used by retries and ensureConnected
    // failures).
    void closeTransport() {
        if (connection_ != nullptr) {
            closeSession();
            if (dbus_connection_get_is_connected(connection_)) {
                dbus_connection_flush(connection_);
            }
            if (filterInstalled_) {
                dbus_connection_remove_filter(connection_, &Impl::filterThunk,
                                              this);
                filterInstalled_ = false;
            }
            dbus_connection_close(connection_);
            dbus_connection_unref(connection_);
            connection_ = nullptr;
        }
        sender_.clear();
        sessionPath_.clear();
        createRequestPath_.clear();
        createReplyPath_.clear();
        bindRequestPath_.clear();
        bindReplyPath_.clear();
        createSerial_ = 0;
        bindSerial_ = 0;
        closeTransportPending_ = false;
    }

    void release() {
        closeTransport();
        callback_ = nullptr;
        spec_ = HotkeySpec{};
        trigger_.clear();
        attemptsMade_ = 0;
        maxAttempts_ = 0;
        nextRetryAtMs_ = 0;
        phase_ = Phase::Idle;
    }

    void failAsync(const std::string& message) { scheduleRetry(message); }

    void failResponse(dbus_uint32_t response, const char* stage) {
        std::string detail;
        if (response == 1) {
            detail = "was cancelled";
        } else {
            detail = "failed (response " + std::to_string(response) + ")";
        }
        failAsync(std::string("GlobalShortcuts portal ") + stage + " " +
                  detail);
    }

    DBusHandlerResult handleMessage(DBusMessage* message) {
        const int type = dbus_message_get_type(message);
        if (type == DBUS_MESSAGE_TYPE_ERROR) {
            const dbus_uint32_t reply = dbus_message_get_reply_serial(message);
            if (reply != 0 &&
                (reply == createSerial_ || reply == bindSerial_)) {
                const char* name = dbus_message_get_error_name(message);
                failAsync(std::string("GlobalShortcuts portal call failed (") +
                          (name ? name : "error") + ")");
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }
        if (type == DBUS_MESSAGE_TYPE_METHOD_RETURN) {
            const dbus_uint32_t reply = dbus_message_get_reply_serial(message);
            if (reply != 0 && (reply == createSerial_ || reply == bindSerial_)) {
                DBusMessageIter args;
                if (dbus_message_iter_init(message, &args)) {
                    if (auto path = readObjectPathArg(&args)) {
                        if (reply == createSerial_) {
                            createReplyPath_ = std::move(*path);
                        } else {
                            bindReplyPath_ = std::move(*path);
                        }
                    }
                }
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }
        if (type != DBUS_MESSAGE_TYPE_SIGNAL) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }

        if (dbus_message_is_signal(message, kRequestInterface, "Response")) {
            const char* path = dbus_message_get_path(message);
            if (path == nullptr) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
            const bool createResponse =
                phase_ == Phase::CreatingSession &&
                (std::strcmp(path, createRequestPath_.c_str()) == 0 ||
                 (!createReplyPath_.empty() &&
                  std::strcmp(path, createReplyPath_.c_str()) == 0));
            const bool bindResponse =
                phase_ == Phase::BindingShortcuts &&
                (std::strcmp(path, bindRequestPath_.c_str()) == 0 ||
                 (!bindReplyPath_.empty() &&
                  std::strcmp(path, bindReplyPath_.c_str()) == 0));
            if (!createResponse && !bindResponse) {
                return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
            }
            handleResponse(message);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_signal(message, kGlobalShortcutsInterface,
                                   "Activated")) {
            return handleActivated(message);
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    void handleResponse(DBusMessage* message) {
        DBusMessageIter args;
        dbus_uint32_t response = 0;
        if (!dbus_message_iter_init(message, &args) ||
            dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_UINT32) {
            failAsync("GlobalShortcuts portal sent a malformed response");
            return;
        }
        dbus_message_iter_get_basic(&args, &response);

        if (phase_ == Phase::CreatingSession) {
            if (response != 0) {
                failResponse(response, "CreateSession");
                return;
            }
            if (!dbus_message_iter_next(&args)) {
                failAsync("GlobalShortcuts portal returned no session handle");
                return;
            }
            std::optional<std::string> handle = readSessionHandle(&args);
            if (!handle) {
                failAsync("GlobalShortcuts portal returned no session handle");
                return;
            }
            sessionPath_ = std::move(*handle);
            startBindShortcuts();
            return;
        }
        if (phase_ == Phase::BindingShortcuts) {
            if (response != 0) {
                failResponse(response, "BindShortcuts");
                return;
            }
            if (!dbus_message_iter_next(&args)) {
                failAsync(
                    "GlobalShortcuts portal returned no shortcut bindings");
                return;
            }
            const BoundShortcuts bound = readBoundShortcuts(&args);
            if (!bound.present) {
                failAsync(
                    "GlobalShortcuts portal returned no shortcut bindings");
                return;
            }
            if (!bound.hasToggle) {
                failAsync(
                    "GlobalShortcuts portal did not bind the toggle shortcut");
                return;
            }
            if (bound.hasUnexpected) {
                failAsync(
                    "GlobalShortcuts portal bound an unexpected shortcut");
                return;
            }
            phase_ = Phase::Bound;
            logInfo("registered global hotkey {} (GlobalShortcuts portal)",
                    hotkeyToString(spec_).c_str());
            return;
        }
    }

    void startBindShortcuts() {
        const std::string bindToken = nextToken("bind");
        bindRequestPath_ = requestPathFor(bindToken);
        bindReplyPath_.clear();
        phase_ = Phase::BindingShortcuts;

        DBusMessage* message = dbus_message_new_method_call(
            kPortalService, kPortalPath, kGlobalShortcutsInterface,
            "BindShortcuts");
        if (message == nullptr) {
            failAsync("cannot allocate the BindShortcuts message");
            return;
        }
        DBusMessageIter args;
        dbus_message_iter_init_append(message, &args);
        const char* session = sessionPath_.c_str();
        bool ok = dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH,
                                                 &session);

        DBusMessageIter shortcuts;
        if (ok) {
            ok = dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY,
                                                  "(sa{sv})", &shortcuts);
        }
        if (ok) {
            bool entries = true;
            DBusMessageIter shortcut;
            if (dbus_message_iter_open_container(&shortcuts, DBUS_TYPE_STRUCT,
                                                 nullptr, &shortcut)) {
                const char* id = kShortcutId;
                bool entryOk = dbus_message_iter_append_basic(
                    &shortcut, DBUS_TYPE_STRING, &id);
                DBusMessageIter properties;
                const bool propertiesOpen =
                    entryOk &&
                    dbus_message_iter_open_container(&shortcut,
                                                     DBUS_TYPE_ARRAY, "{sv}",
                                                     &properties);
                if (propertiesOpen) {
                    const char* description = kShortcutDescription;
                    const bool propsOk =
                        appendVariantString(&properties, "description",
                                            description) &&
                        appendVariantString(&properties, "preferred_trigger",
                                            trigger_.c_str());
                    if (!propsOk) entryOk = false;
                    if (!dbus_message_iter_close_container(&shortcut,
                                                           &properties)) {
                        entryOk = false;
                    }
                } else {
                    entryOk = false;
                }
                if (!dbus_message_iter_close_container(&shortcuts,
                                                       &shortcut)) {
                    entryOk = false;
                }
                if (!entryOk) entries = false;
            } else {
                entries = false;
            }
            if (!dbus_message_iter_close_container(&args, &shortcuts)) {
                entries = false;
            }
            ok = entries;
        }

        const char* parent = "";
        if (ok) {
            ok = dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING,
                                                &parent);
        }
        DBusMessageIter options;
        if (ok) {
            ok = dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY,
                                                  "{sv}", &options);
        }
        if (ok) {
            bool entries = appendVariantString(&options, "handle_token",
                                               bindToken.c_str());
            if (!dbus_message_iter_close_container(&args, &options)) {
                entries = false;
            }
            ok = entries;
        }

        dbus_uint32_t serial = 0;
        if (ok) {
            ok = dbus_connection_send(connection_, message, &serial) != FALSE;
        }
        dbus_message_unref(message);
        if (!ok) {
            failAsync("cannot send BindShortcuts to the GlobalShortcuts portal");
            return;
        }
        bindSerial_ = serial;
        dbus_connection_flush(connection_);
        logDebug("hotkey: GlobalShortcuts BindShortcuts requested for {}",
                 hotkeyToString(spec_).c_str());
    }

    DBusHandlerResult handleActivated(DBusMessage* message) {
        DBusMessageIter args;
        if (!dbus_message_iter_init(message, &args)) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }
        const int sessionType = dbus_message_iter_get_arg_type(&args);
        const char* session = nullptr;
        if (sessionType == DBUS_TYPE_OBJECT_PATH ||
            sessionType == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&args, &session);
        }
        const char* shortcutId = nullptr;
        if (dbus_message_iter_next(&args) &&
            dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&args, &shortcutId);
        }
        std::string activationToken;
        // Activated(o session, s shortcut_id, t timestamp, a{sv} options).
        // The timestamp and options are optional from the client's point of
        // view: a missing or malformed tail still lets the hotkey fire.
        // Advances past timestamp and options.
        // NOLINTNEXTLINE(misc-redundant-expression)
        if (dbus_message_iter_next(&args) &&
            dbus_message_iter_next(&args)) {
            activationToken = readActivationToken(&args);
        }
        if (session != nullptr && shortcutId != nullptr &&
            phase_ == Phase::Bound &&
            std::strcmp(session, sessionPath_.c_str()) == 0 &&
            std::strcmp(shortcutId, kShortcutId) == 0) {
            if (callback_) callback_(activationToken);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    DBusConnection* connection_ = nullptr;
    std::function<void(std::string_view)> callback_;
    HotkeySpec spec_;
    std::string trigger_;
    std::string sender_;
    std::string sessionPath_;
    std::string createRequestPath_;
    std::string createReplyPath_;
    std::string bindRequestPath_;
    std::string bindReplyPath_;
    dbus_uint32_t createSerial_ = 0;
    dbus_uint32_t bindSerial_ = 0;
    uint64_t tokenCounter_ = 0;
    int attemptsMade_ = 0;
    int maxAttempts_ = 0;
    int64_t nextRetryAtMs_ = 0;
    Phase phase_ = Phase::Idle;
    bool filterInstalled_ = false;
    bool closeTransportPending_ = false;
    std::function<int64_t()> clock_;
};

#else  // !defined(POPTERM_HAVE_DBUS)

struct LinuxPortalHotkey::Impl {
    PortalHotkeyStatus status() const { return {}; }
    std::vector<int> eventFds() const { return {}; }
    std::optional<int64_t> nextTimeoutMs() const { return std::nullopt; }
};

#endif  // defined(POPTERM_HAVE_DBUS)

LinuxPortalHotkey::LinuxPortalHotkey(std::function<int64_t()> clockMs)
    : impl_(std::make_unique<Impl>(std::move(clockMs))) {}

LinuxPortalHotkey::~LinuxPortalHotkey() = default;

bool LinuxPortalHotkey::registerHotkey(
    const HotkeySpec& spec, std::function<void(std::string_view)> cb,
    std::string* err) {
#if defined(POPTERM_HAVE_DBUS)
    return impl_->registerHotkey(spec, std::move(cb), err);
#else
    (void)spec;
    (void)cb;
    setError(err,
             "GlobalShortcuts portal unavailable (built without dbus-1)");
    return false;
#endif
}

void LinuxPortalHotkey::unregister() {
#if defined(POPTERM_HAVE_DBUS)
    impl_->unregister();
#endif
}

bool LinuxPortalHotkey::isRegistered() const {
#if defined(POPTERM_HAVE_DBUS)
    return impl_->active();
#else
    return false;
#endif
}

HotkeyState LinuxPortalHotkey::state() const {
#if defined(POPTERM_HAVE_DBUS)
    return impl_->status().state;
#else
    return HotkeyState::Idle;
#endif
}

PortalHotkeyStatus LinuxPortalHotkey::status() const {
    return impl_->status();
}

void LinuxPortalHotkey::poll() {
#if defined(POPTERM_HAVE_DBUS)
    impl_->poll();
#endif
}

std::vector<int> LinuxPortalHotkey::eventFds() const {
#if defined(POPTERM_HAVE_DBUS)
    return impl_->eventFds();
#else
    return {};
#endif
}

std::optional<int64_t> LinuxPortalHotkey::nextTimeoutMs() const {
#if defined(POPTERM_HAVE_DBUS)
    return impl_->nextTimeoutMs();
#else
    return std::nullopt;
#endif
}

}  // namespace pt
