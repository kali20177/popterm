// Linux desktop notifications through the freedesktop.org D-Bus interface.
//
// org.freedesktop.Notifications.Notify is the only call this backend makes. A
// notification daemon is not part of the session bus contract, so the backend
// first asks the bus whether anyone owns the service name: without an owner
// nothing would be displayed, and reporting false lets the application fall
// back to flashing the window instead of silently losing the alert.
//
// Without libdbus-1 at configure time the whole file compiles to the
// documented false returns; no D-Bus headers are included and no link
// dependency is added.

#include "platform/linux/LinuxNotifications.h"

#if defined(POPTERM_HAVE_DBUS)
#include <dbus/dbus.h>
#endif

#include <string>

#include "core/AppIdentity.h"
#include "core/Log.h"

namespace pt {
namespace {

#if defined(POPTERM_HAVE_DBUS)

// Well-known name and object of the notification service. No path is fixed by
// the specification, but every daemon serves this one.
constexpr char kNotificationsService[] = "org.freedesktop.Notifications";
constexpr char kNotificationsPath[] = "/org/freedesktop/Notifications";
constexpr char kNotificationsInterface[] = "org.freedesktop.Notifications";

// Cached session-bus connection. Notifications run on the main thread, and a
// reconnect after the bus drops replaces the dead handle.
DBusConnection* sessionBus() {
    static DBusConnection* bus = nullptr;

    if (bus != nullptr) {
        if (dbus_connection_get_is_connected(bus)) return bus;
        dbus_connection_unref(bus);  // shared bus connection
        bus = nullptr;
    }

    // libdbus is thread-aware; initialize its locks once before the first
    // connection, like LinuxTray.cpp does.
    static const dbus_bool_t threadsReady = dbus_threads_init_default();
    (void)threadsReady;

    DBusError error;
    dbus_error_init(&error);
    bus = dbus_bus_get(DBUS_BUS_SESSION, &error);
    if (bus == nullptr) {
        // A headless session has no bus at all; this is a normal environment
        // and the caller already falls back to flashing.
        logDebug("notify: cannot connect to the session bus ({})",
                 error.message ? error.message : "unknown error");
        dbus_error_free(&error);
        return nullptr;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    return bus;
}

void appendEmptyStringArray(DBusMessageIter* args) {
    DBusMessageIter actions;
    if (!dbus_message_iter_open_container(args, DBUS_TYPE_ARRAY, "s",
                                          &actions)) {
        return;
    }
    dbus_message_iter_close_container(args, &actions);
}

void appendVariantString(DBusMessageIter* dict, const char* key,
                         const char* value) {
    DBusMessageIter entry;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry)) {
        return;
    }
    bool ok = dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    DBusMessageIter variant;
    if (ok && dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s",
                                               &variant)) {
        ok = dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING,
                                            &value);
        if (!dbus_message_iter_close_container(&entry, &variant)) ok = false;
    } else {
        ok = false;
    }
    if (!dbus_message_iter_close_container(dict, &entry)) ok = false;
    (void)ok;
}

void appendNotificationHints(DBusMessageIter* args) {
    DBusMessageIter hints;
    if (!dbus_message_iter_open_container(args, DBUS_TYPE_ARRAY, "{sv}",
                                          &hints)) {
        return;
    }
    // The desktop-entry hint lets the daemon resolve the app icon and name
    // from popterm.desktop; app_icon names the same icon theme entry.
    appendVariantString(&hints, "desktop-entry", kAppId);
    dbus_message_iter_close_container(args, &hints);
}

#endif  // defined(POPTERM_HAVE_DBUS)

}  // namespace

bool linuxNotificationsCompiledIn() {
#if defined(POPTERM_HAVE_DBUS)
    return true;
#else
    return false;
#endif
}

bool sendLinuxNotification(std::string_view title, std::string_view body) {
#if !defined(POPTERM_HAVE_DBUS)
    (void)title;
    (void)body;
    return false;
#else
    if (title.empty() && body.empty()) return false;

    DBusConnection* bus = sessionBus();
    if (bus == nullptr) return false;

    // The bus, not this process, starts daemons on demand, so a missing owner
    // means the notification would go nowhere. Notifications are rate limited
    // by the caller to at most one per 500 ms, so this local round trip never
    // runs in a hot loop.
    DBusError error;
    dbus_error_init(&error);
    const dbus_bool_t hasOwner =
        dbus_bus_name_has_owner(bus, kNotificationsService, &error);
    if (hasOwner == FALSE) {
        logDebug("notify: no notification daemon ({}); flashing instead",
                 error.message ? error.message : "service has no owner");
        dbus_error_free(&error);
        return false;
    }
    dbus_error_free(&error);

    DBusMessage* message = dbus_message_new_method_call(
        kNotificationsService, kNotificationsPath, kNotificationsInterface,
        "Notify");
    if (message == nullptr) return false;

    // Notify(s app_name, u replaces_id, s app_icon, s summary, s body,
    //        as actions, a{sv} hints, i expire_timeout)
    std::string summary(title);
    // A daemon shows the summary in bold and commonly rejects an empty one;
    // OSC 9 has no title, so use the application name.
    if (summary.empty()) summary = kAppName;
    const std::string text(body);

    DBusMessageIter args;
    dbus_message_iter_init_append(message, &args);
    const char* appName = kAppName;
    const dbus_uint32_t replacesId = 0;
    const char* appIcon = kAppIconName;
    const char* summaryText = summary.c_str();
    const char* bodyText = text.c_str();
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &appName);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &replacesId);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &appIcon);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &summaryText);
    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &bodyText);
    appendEmptyStringArray(&args);
    appendNotificationHints(&args);
    const dbus_int32_t expireTimeout = -1;  // daemon default
    dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &expireTimeout);

    // Send-and-forget: a notification needs no reply, and waiting for the
    // daemon would block the frame loop. A dead connection is the one failure
    // detectable here.
    const dbus_bool_t sent = dbus_connection_send(bus, message, nullptr);
    dbus_message_unref(message);
    if (sent == FALSE) return false;
    dbus_connection_flush(bus);
    return true;
#endif
}

}  // namespace pt
