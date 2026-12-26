// Linux tray backend.
//
// When the build found libdbus-1 at configure time this is a minimal
// StatusNotifierItem: the item object (org.kde.StatusNotifierItem) exposes the
// title/tooltip/icon and an Activate method, a com.canonical.dbusmenu object
// serves the Show/Hide, Settings and Quit entries, and the item registers with
// org.kde.StatusNotifierWatcher on the session bus. Everything runs on the main
// thread and is pumped from ITray::pollEvents(), so a menu click reaches the
// App from the same thread that owns the window.
//
// Without libdbus-1 the same file compiles to a documented no-op: the tray is
// not advertised in PlatformCapabilities and one log line points at the hotkey
// and `popterm --toggle` fallbacks. libdbus-1 is optional and never a required
// dependency.
//
// TODO(linux-tray): the deferred pieces of a fuller SNI integration are
//   - org.kde.StatusNotifierItem properties/signals beyond the ones below:
//     AttentionIconPixmap/AttentionMovieName/OverlayIconPixmap (pixmap data,
//     not only the IconName lookup) and the NewIcon/NewAttentionIcon/
//     NewOverlayIcon signals when the icon actually changes;
//   - com.canonical.dbusmenu ItemsPropertiesUpdated signal (LayoutUpdated is
//     emitted when the Check for Updates label changes; the menu is still
//     rebuilt on every GetLayout);
//   - org.kde.StatusNotifierWatcher signals (StatusNotifierHostRegistered,
//     StatusNotifierItemRegistered) to re-register after a host restart;
//   - an icon-theme path or embedded pixbufs for desktops that do not ship
//     "utilities-terminal".

#include "platform/linux/LinuxTray.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(POPTERM_HAVE_DBUS)
#include <dbus/dbus.h>
#include <unistd.h>
#endif

#include "core/Log.h"
#include "platform/IPlatform.h"

namespace pt {
namespace {

#if defined(POPTERM_HAVE_DBUS)

// ---------------------------------------------------------------------------
// StatusNotifierItem + DBusMenu
// ---------------------------------------------------------------------------

constexpr char kItemPath[] = "/StatusNotifierItem";
constexpr char kMenuPath[] = "/MenuBar";
constexpr char kItemInterface[] = "org.kde.StatusNotifierItem";
constexpr char kMenuInterface[] = "com.canonical.dbusmenu";
constexpr char kPropertiesInterface[] = "org.freedesktop.DBus.Properties";
constexpr char kWatcherService[] = "org.kde.StatusNotifierWatcher";
constexpr char kWatcherPath[] = "/StatusNotifierWatcher";
constexpr char kWatcherInterface[] = "org.kde.StatusNotifierWatcher";

// A themed icon name available on stock GNOME/KDE icon themes. Desktops
// without it render their own fallback.
constexpr char kIconName[] = "utilities-terminal";

constexpr char kMenuShowHide[] = "Show/Hide popterm";
constexpr char kMenuSettings[] = "Settings";
constexpr char kMenuCheckUpdate[] = "Check for Updates…";
constexpr char kMenuQuit[] = "Quit popterm";

constexpr dbus_int32_t kMenuIdShowHide = 1;
constexpr dbus_int32_t kMenuIdSettings = 2;
constexpr dbus_int32_t kMenuIdSeparator = 3;
constexpr dbus_int32_t kMenuIdQuit = 4;
constexpr dbus_int32_t kMenuIdCheckUpdate = 5;

const char* baseMenuLabel(dbus_int32_t id) {
    switch (id) {
        case kMenuIdShowHide:
            return kMenuShowHide;
        case kMenuIdSettings:
            return kMenuSettings;
        case kMenuIdCheckUpdate:
            return kMenuCheckUpdate;
        case kMenuIdQuit:
            return kMenuQuit;
        default:
            return "";
    }
}

const char* menuType(dbus_int32_t id) {
    return id == kMenuIdSeparator ? "separator" : "standard";
}

// Appends a `{sv}` entry. The dictionary itself is opened by the caller so
// these helpers can stay free of DBusMessageIter lifetime juggling.
void appendVariantString(DBusMessageIter* dict, const char* key,
                         const char* value) {
    DBusMessageIter entry;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry)) {
        return;
    }
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    DBusMessageIter variant;
    if (dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s",
                                         &variant)) {
        dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
        dbus_message_iter_close_container(&entry, &variant);
    }
    dbus_message_iter_close_container(dict, &entry);
}

void appendVariantBool(DBusMessageIter* dict, const char* key, bool value) {
    DBusMessageIter entry;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry)) {
        return;
    }
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    DBusMessageIter variant;
    if (dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b",
                                         &variant)) {
        dbus_bool_t raw = value ? TRUE : FALSE;
        dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &raw);
        dbus_message_iter_close_container(&entry, &variant);
    }
    dbus_message_iter_close_container(dict, &entry);
}

DBusHandlerResult replyEmpty(DBusConnection* connection,
                             DBusMessage* message) {
    DBusMessage* reply = dbus_message_new_method_return(message);
    if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
    dbus_connection_send(connection, reply, nullptr);
    dbus_message_unref(reply);
    return DBUS_HANDLER_RESULT_HANDLED;
}

DBusHandlerResult replyError(DBusConnection* connection, DBusMessage* message,
                             const char* name, const char* text) {
    DBusMessage* reply = dbus_message_new_error(message, name, text);
    if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
    dbus_connection_send(connection, reply, nullptr);
    dbus_message_unref(reply);
    return DBUS_HANDLER_RESULT_HANDLED;
}

bool readStringArg(DBusMessageIter* iter, const char** out) {
    if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_STRING) return false;
    dbus_message_iter_get_basic(iter, out);
    return true;
}

bool readInt32Arg(DBusMessageIter* iter, dbus_int32_t* out) {
    if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_INT32) return false;
    dbus_message_iter_get_basic(iter, out);
    return true;
}

std::vector<dbus_int32_t> readIds(DBusMessageIter* iter) {
    std::vector<dbus_int32_t> ids;
    if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_ARRAY) return ids;
    DBusMessageIter array;
    dbus_message_iter_recurse(iter, &array);
    while (dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_INT32) {
        dbus_int32_t id = 0;
        dbus_message_iter_get_basic(&array, &id);
        ids.push_back(id);
        if (!dbus_message_iter_next(&array)) break;
    }
    return ids;
}

class SniTray final : public ITray {
public:
    SniTray() {
        itemVtable_.message_function = &SniTray::itemMessageThunk;
        menuVtable_.message_function = &SniTray::menuMessageThunk;
    }

    ~SniTray() override { disconnect(); }

    void setActions(TrayActions actions) override {
        actions_ = std::move(actions);
    }

    void setTooltip(std::string_view text) override {
        tooltip_.assign(text);
        emitNewToolTip();
    }

    void setTitle(std::string_view text) override {
        title_.assign(text);
        emitNewTitle();
    }

    void setUpdateAvailable(std::string_view version) override {
        std::string label;
        if (version.empty()) {
            label = kMenuCheckUpdate;
        } else {
            label = "Update Available: " + std::string(version) + "…";
        }
        if (label == updateLabel_) return;
        updateLabel_ = std::move(label);
        if (connection_) {
            ++revision_;
            emitLayoutUpdated();
        }
    }

    void setVisible(bool visible) override {
        visible_ = visible;
        if (visible && !ensureConnected()) return;
        emitNewStatus();
    }

    void pollEvents() override {
        if (!connection_) return;
        if (!dbus_connection_get_is_connected(connection_) ||
            !dbus_connection_read_write(connection_, 0)) {
            if (!disconnectLogged_) {
                disconnectLogged_ = true;
                logWarn("tray: session bus connection closed; the tray icon "
                        "will not update (hotkey and IPC still work)");
            }
            // Drop the dead connection so its descriptor stops waking the
            // main loop; setVisible(true) can still reconnect later.
            disconnect();
            return;
        }
        while (dbus_connection_dispatch(connection_) ==
               DBUS_DISPATCH_DATA_REMAINS) {
        }
    }

    std::vector<int> eventFds() const override {
        std::vector<int> fds;
        if (!connection_) return fds;
        int fd = -1;
        if (dbus_connection_get_unix_fd(connection_, &fd) && fd >= 0) {
            fds.push_back(fd);
        }
        return fds;
    }

private:
    // --- connection and registration -------------------------------------

    bool ensureConnected() {
        if (connection_) return true;

        // libdbus is thread-aware; initialize its locks once before the first
        // connection. All our calls stay on the main thread.
        static const dbus_bool_t threadsReady = dbus_threads_init_default();
        (void)threadsReady;

        DBusError error;
        dbus_error_init(&error);
        connection_ = dbus_bus_get(DBUS_BUS_SESSION, &error);
        if (!connection_) {
            logWarn("tray: cannot connect to the session bus ({}); use the "
                    "global hotkey or `popterm --toggle`",
                    error.message ? error.message : "unknown error");
            dbus_error_free(&error);
            return false;
        }
        dbus_connection_set_exit_on_disconnect(connection_, FALSE);

        serviceName_ = std::string("org.kde.StatusNotifierItem-") +
                       std::to_string(static_cast<long long>(getpid())) + "-1";
        const int request = dbus_bus_request_name(
            connection_, serviceName_.c_str(), DBUS_NAME_FLAG_DO_NOT_QUEUE,
            &error);
        if (request != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
            logWarn("tray: cannot own {} ({}); the tray icon is disabled",
                    serviceName_.c_str(),
                    error.message ? error.message : "name already taken");
            dbus_error_free(&error);
            disconnect();
            return false;
        }

        if (!dbus_connection_register_object_path(connection_, kItemPath,
                                                  &itemVtable_, this) ||
            !dbus_connection_register_object_path(connection_, kMenuPath,
                                                  &menuVtable_, this)) {
            logWarn("tray: cannot register the StatusNotifierItem object "
                    "paths; the tray icon is disabled");
            disconnect();
            return false;
        }

        registerWithWatcher();
        logInfo("tray: StatusNotifierItem registered as {}",
                serviceName_.c_str());
        return true;
    }

    void registerWithWatcher() {
        DBusMessage* message = dbus_message_new_method_call(
            kWatcherService, kWatcherPath, kWatcherInterface,
            "RegisterStatusNotifierItem");
        if (!message) return;
        const char* service = serviceName_.c_str();
        dbus_message_append_args(message, DBUS_TYPE_STRING, &service,
                                 DBUS_TYPE_INVALID);

        DBusError error;
        dbus_error_init(&error);
        DBusMessage* reply =
            dbus_connection_send_with_reply_and_block(connection_, message,
                                                      1000, &error);
        dbus_message_unref(message);
        if (!reply) {
            // A missing watcher is common: GNOME needs an SNI extension, and
            // a headless session has no host at all. Keep the item registered
            // so a host that appears later can still find it.
            logWarn("tray: org.kde.StatusNotifierWatcher registration failed "
                    "({}); no tray host is available",
                    error.message ? error.message : "unknown error");
            dbus_error_free(&error);
            return;
        }
        dbus_message_unref(reply);
    }

    void disconnect() {
        if (!connection_) return;
        if (dbus_connection_get_is_connected(connection_)) {
            if (!serviceName_.empty()) {
                dbus_bus_release_name(connection_, serviceName_.c_str(),
                                      nullptr);
            }
            dbus_connection_flush(connection_);
        }
        dbus_connection_unregister_object_path(connection_, kItemPath);
        dbus_connection_unregister_object_path(connection_, kMenuPath);
        dbus_connection_unref(connection_);  // shared bus connection
        connection_ = nullptr;
    }

    // --- signals ----------------------------------------------------------

    void sendSignal(DBusMessage* message) {
        if (!connection_ || !message) return;
        dbus_connection_send(connection_, message, nullptr);
        dbus_message_unref(message);
    }

    void emitNewTitle() {
        if (!connection_) return;
        DBusMessage* message =
            dbus_message_new_signal(kItemPath, kItemInterface, "NewTitle");
        if (!message) return;
        DBusMessageIter args;
        dbus_message_iter_init_append(message, &args);
        const char* title = title_.c_str();
        dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &title);
        sendSignal(message);
    }

    void appendToolTipStruct(DBusMessageIter* parent) const {
        DBusMessageIter tooltip;
        if (!dbus_message_iter_open_container(parent, DBUS_TYPE_STRUCT, nullptr,
                                              &tooltip)) {
            return;
        }
        const char* icon = "";
        dbus_message_iter_append_basic(&tooltip, DBUS_TYPE_STRING, &icon);
        DBusMessageIter icons;
        if (dbus_message_iter_open_container(&tooltip, DBUS_TYPE_ARRAY,
                                             "(iiay)", &icons)) {
            dbus_message_iter_close_container(&tooltip, &icons);
        }
        const char* title = title_.c_str();
        dbus_message_iter_append_basic(&tooltip, DBUS_TYPE_STRING, &title);
        const char* subtitle = tooltip_.c_str();
        dbus_message_iter_append_basic(&tooltip, DBUS_TYPE_STRING, &subtitle);
        dbus_message_iter_close_container(parent, &tooltip);
    }

    void emitNewToolTip() {
        if (!connection_) return;
        DBusMessage* message =
            dbus_message_new_signal(kItemPath, kItemInterface, "NewToolTip");
        if (!message) return;
        DBusMessageIter args;
        dbus_message_iter_init_append(message, &args);
        appendToolTipStruct(&args);
        sendSignal(message);
    }

    void emitNewStatus() {
        if (!connection_) return;
        DBusMessage* message =
            dbus_message_new_signal(kItemPath, kItemInterface, "NewStatus");
        if (!message) return;
        DBusMessageIter args;
        dbus_message_iter_init_append(message, &args);
        const char* status = visible_ ? "Active" : "Passive";
        dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &status);
        sendSignal(message);
    }

    void emitLayoutUpdated() {
        if (!connection_) return;
        DBusMessage* message =
            dbus_message_new_signal(kMenuPath, kMenuInterface, "LayoutUpdated");
        if (!message) return;
        DBusMessageIter args;
        dbus_message_iter_init_append(message, &args);
        dbus_uint32_t revision = revision_;
        dbus_int32_t parent = 0;
        dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &revision);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &parent);
        sendSignal(message);
    }

    const char* menuLabelFor(dbus_int32_t id) const {
        if (id == kMenuIdCheckUpdate) return updateLabel_.c_str();
        return baseMenuLabel(id);
    }

    // --- org.kde.StatusNotifierItem ---------------------------------------

    // Appends the value of one SNI property as a variant. Returns false when
    // the property name is unknown (the reply then becomes an error).
    bool appendItemPropertyValue(DBusMessageIter* parent,
                                 const char* name) const {
        DBusMessageIter variant;

        if (std::strcmp(name, "Category") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = "ApplicationStatus";
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "Id") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = "popterm";
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "Title") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = title_.c_str();
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "Status") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = visible_ ? "Active" : "Passive";
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "IconName") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = kIconName;
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "OverlayIconName") == 0 ||
            std::strcmp(name, "AttentionIconName") == 0 ||
            std::strcmp(name, "IconThemePath") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = "";
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "IconPixmap") == 0 ||
            std::strcmp(name, "OverlayIconPixmap") == 0 ||
            std::strcmp(name, "AttentionIconPixmap") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "a(iiay)", &variant)) {
                return false;
            }
            DBusMessageIter pixels;
            if (dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY,
                                                 "(iiay)", &pixels)) {
                dbus_message_iter_close_container(&variant, &pixels);
            }
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "ToolTip") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "(sa(iiay)ss)", &variant)) {
                return false;
            }
            appendToolTipStruct(&variant);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "Menu") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "o", &variant)) {
                return false;
            }
            const char* path = kMenuPath;
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_OBJECT_PATH,
                                           &path);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "ItemIsMenu") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "b", &variant)) {
                return false;
            }
            dbus_bool_t value = FALSE;
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "WindowId") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "i", &variant)) {
                return false;
            }
            dbus_int32_t value = 0;
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_INT32, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        return false;
    }

    void appendItemProperty(DBusMessageIter* dict, const char* name) const {
        DBusMessageIter entry;
        if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY,
                                              nullptr, &entry)) {
            return;
        }
        dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &name);
        if (!appendItemPropertyValue(&entry, name)) {
            // Only the names in kProperties are requested; keep the open
            // container valid if a future name is added without a value.
            DBusMessageIter variant;
            if (dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                                 "s", &variant)) {
                const char* empty = "";
                dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING,
                                               &empty);
                dbus_message_iter_close_container(&entry, &variant);
            }
        }
        dbus_message_iter_close_container(dict, &entry);
    }

    DBusHandlerResult handleItemGet(DBusConnection* connection,
                                    DBusMessage* message) {
        DBusMessageIter args;
        const char* interfaceName = nullptr;
        const char* propertyName = nullptr;
        if (!dbus_message_iter_init(message, &args) ||
            !readStringArg(&args, &interfaceName) ||
            !dbus_message_iter_next(&args) ||
            !readStringArg(&args, &propertyName)) {
            return replyError(connection, message,
                              "org.freedesktop.DBus.Error.InvalidArgs",
                              "expected interface and property name");
        }
        if (std::strcmp(interfaceName, kItemInterface) != 0) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }

        DBusMessage* reply = dbus_message_new_method_return(message);
        if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
        DBusMessageIter out;
        dbus_message_iter_init_append(reply, &out);
        if (!appendItemPropertyValue(&out, propertyName)) {
            dbus_message_unref(reply);
            return replyError(connection, message,
                              "org.freedesktop.DBus.Error.UnknownProperty",
                              propertyName);
        }
        dbus_connection_send(connection, reply, nullptr);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    DBusHandlerResult handleItemGetAll(DBusConnection* connection,
                                       DBusMessage* message) {
        DBusMessageIter args;
        const char* interfaceName = nullptr;
        if (!dbus_message_iter_init(message, &args) ||
            !readStringArg(&args, &interfaceName)) {
            return replyError(connection, message,
                              "org.freedesktop.DBus.Error.InvalidArgs",
                              "expected an interface name");
        }
        if (std::strcmp(interfaceName, kItemInterface) != 0) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }

        static constexpr const char* kProperties[] = {
            "Category",       "Id",
            "Title",          "Status",
            "IconName",       "IconPixmap",
            "OverlayIconName", "OverlayIconPixmap",
            "AttentionIconName", "AttentionIconPixmap",
            "ToolTip",        "Menu",
            "ItemIsMenu",     "WindowId",
            "IconThemePath",
        };

        DBusMessage* reply = dbus_message_new_method_return(message);
        if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
        DBusMessageIter out;
        dbus_message_iter_init_append(reply, &out);
        DBusMessageIter dict;
        if (dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "{sv}",
                                             &dict)) {
            for (const char* property : kProperties) {
                appendItemProperty(&dict, property);
            }
            dbus_message_iter_close_container(&out, &dict);
        }
        dbus_connection_send(connection, reply, nullptr);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    DBusHandlerResult handleItem(DBusConnection* connection,
                                 DBusMessage* message) {
        if (dbus_message_is_method_call(message, kPropertiesInterface,
                                        "Get")) {
            return handleItemGet(connection, message);
        }
        if (dbus_message_is_method_call(message, kPropertiesInterface,
                                        "GetAll")) {
            return handleItemGetAll(connection, message);
        }
        if (dbus_message_is_method_call(message, kItemInterface, "Activate") ||
            dbus_message_is_method_call(message, kItemInterface,
                                        "SecondaryActivate")) {
            if (actions_.toggle) actions_.toggle();
            return replyEmpty(connection, message);
        }
        if (dbus_message_is_method_call(message, kItemInterface,
                                        "ContextMenu") ||
            dbus_message_is_method_call(message, kItemInterface, "Scroll")) {
            // The host renders the menu from the com.canonical.dbusmenu
            // object; nothing to do locally.
            return replyEmpty(connection, message);
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    // --- com.canonical.dbusmenu -------------------------------------------

    void appendMenuProperties(DBusMessageIter* array, dbus_int32_t id) const {
        DBusMessageIter item;
        if (!dbus_message_iter_open_container(array, DBUS_TYPE_STRUCT, nullptr,
                                              &item)) {
            return;
        }
        dbus_message_iter_append_basic(&item, DBUS_TYPE_INT32, &id);
        DBusMessageIter properties;
        if (dbus_message_iter_open_container(&item, DBUS_TYPE_ARRAY, "{sv}",
                                             &properties)) {
            if (id != kMenuIdSeparator) {
                appendVariantString(&properties, "label", menuLabelFor(id));
            }
            appendVariantBool(&properties, "enabled",
                              id != kMenuIdSeparator);
            appendVariantBool(&properties, "visible", true);
            appendVariantString(&properties, "type", menuType(id));
            dbus_message_iter_close_container(&item, &properties);
        }
        dbus_message_iter_close_container(array, &item);
    }

    void appendMenuEntry(DBusMessageIter* children, dbus_int32_t id) const {
        DBusMessageIter variant;
        if (!dbus_message_iter_open_container(children, DBUS_TYPE_VARIANT,
                                              "(ia{sv}av)", &variant)) {
            return;
        }
        DBusMessageIter item;
        if (dbus_message_iter_open_container(&variant, DBUS_TYPE_STRUCT,
                                             nullptr, &item)) {
            dbus_message_iter_append_basic(&item, DBUS_TYPE_INT32, &id);
            DBusMessageIter properties;
            if (dbus_message_iter_open_container(&item, DBUS_TYPE_ARRAY,
                                                 "{sv}", &properties)) {
                if (id != kMenuIdSeparator) {
                    appendVariantString(&properties, "label", menuLabelFor(id));
                }
                appendVariantBool(&properties, "enabled",
                                  id != kMenuIdSeparator);
                appendVariantBool(&properties, "visible", true);
                appendVariantString(&properties, "type", menuType(id));
                dbus_message_iter_close_container(&item, &properties);
            }
            DBusMessageIter noChildren;
            if (dbus_message_iter_open_container(&item, DBUS_TYPE_ARRAY, "v",
                                                 &noChildren)) {
                dbus_message_iter_close_container(&item, &noChildren);
            }
            dbus_message_iter_close_container(&variant, &item);
        }
        dbus_message_iter_close_container(children, &variant);
    }

    void appendMenuLayout(DBusMessageIter* parent) const {
        DBusMessageIter root;
        if (!dbus_message_iter_open_container(parent, DBUS_TYPE_STRUCT, nullptr,
                                              &root)) {
            return;
        }
        dbus_int32_t rootId = 0;
        dbus_message_iter_append_basic(&root, DBUS_TYPE_INT32, &rootId);
        DBusMessageIter properties;
        if (dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "{sv}",
                                             &properties)) {
            appendVariantString(&properties, "children-display", "submenu");
            dbus_message_iter_close_container(&root, &properties);
        }
        DBusMessageIter children;
        if (dbus_message_iter_open_container(&root, DBUS_TYPE_ARRAY, "v",
                                             &children)) {
            appendMenuEntry(&children, kMenuIdShowHide);
            appendMenuEntry(&children, kMenuIdSettings);
            appendMenuEntry(&children, kMenuIdCheckUpdate);
            appendMenuEntry(&children, kMenuIdSeparator);
            appendMenuEntry(&children, kMenuIdQuit);
            dbus_message_iter_close_container(&root, &children);
        }
        dbus_message_iter_close_container(parent, &root);
    }

    void dispatchMenuEvent(dbus_int32_t id, const char* eventId) {
        if (std::strcmp(eventId, "clicked") != 0) return;
        switch (id) {
            case kMenuIdShowHide:
                if (actions_.toggle) actions_.toggle();
                break;
            case kMenuIdSettings:
                if (actions_.settings) actions_.settings();
                break;
            case kMenuIdCheckUpdate:
                if (actions_.checkUpdate) actions_.checkUpdate();
                break;
            case kMenuIdQuit:
                if (actions_.quit) actions_.quit();
                break;
            default:
                break;
        }
    }

    DBusHandlerResult handleMenuGet(DBusConnection* connection,
                                    DBusMessage* message) {
        DBusMessageIter args;
        const char* interfaceName = nullptr;
        const char* propertyName = nullptr;
        if (!dbus_message_iter_init(message, &args) ||
            !readStringArg(&args, &interfaceName) ||
            !dbus_message_iter_next(&args) ||
            !readStringArg(&args, &propertyName)) {
            return replyError(connection, message,
                              "org.freedesktop.DBus.Error.InvalidArgs",
                              "expected interface and property name");
        }
        if (std::strcmp(interfaceName, kMenuInterface) != 0) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }

        DBusMessage* reply = dbus_message_new_method_return(message);
        if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
        DBusMessageIter out;
        dbus_message_iter_init_append(reply, &out);
        if (!appendMenuPropertyValue(&out, propertyName)) {
            dbus_message_unref(reply);
            return replyError(connection, message,
                              "org.freedesktop.DBus.Error.UnknownProperty",
                              propertyName);
        }
        dbus_connection_send(connection, reply, nullptr);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    bool appendMenuPropertyValue(DBusMessageIter* parent,
                                 const char* name) const {
        DBusMessageIter variant;
        if (std::strcmp(name, "Version") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "u", &variant)) {
                return false;
            }
            dbus_uint32_t value = 3;
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_UINT32, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "TextDirection") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = "ltr";
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "Status") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = "normal";
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "IconThemePath") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "as", &variant)) {
                return false;
            }
            DBusMessageIter paths;
            if (dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY,
                                                 "s", &paths)) {
                dbus_message_iter_close_container(&variant, &paths);
            }
            return dbus_message_iter_close_container(parent, &variant);
        }
        return false;
    }

    DBusHandlerResult handleMenuGetAll(DBusConnection* connection,
                                       DBusMessage* message) {
        DBusMessageIter args;
        const char* interfaceName = nullptr;
        if (!dbus_message_iter_init(message, &args) ||
            !readStringArg(&args, &interfaceName)) {
            return replyError(connection, message,
                              "org.freedesktop.DBus.Error.InvalidArgs",
                              "expected an interface name");
        }
        if (std::strcmp(interfaceName, kMenuInterface) != 0) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }

        static constexpr const char* kProperties[] = {
            "Version", "TextDirection", "Status", "IconThemePath"};

        DBusMessage* reply = dbus_message_new_method_return(message);
        if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
        DBusMessageIter out;
        dbus_message_iter_init_append(reply, &out);
        DBusMessageIter dict;
        if (dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "{sv}",
                                             &dict)) {
            for (const char* property : kProperties) {
                DBusMessageIter entry;
                if (!dbus_message_iter_open_container(
                        &dict, DBUS_TYPE_DICT_ENTRY, nullptr, &entry)) {
                    continue;
                }
                dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING,
                                               &property);
                appendMenuPropertyValue(&entry, property);
                dbus_message_iter_close_container(&dict, &entry);
            }
            dbus_message_iter_close_container(&out, &dict);
        }
        dbus_connection_send(connection, reply, nullptr);
        dbus_message_unref(reply);
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    DBusHandlerResult handleMenu(DBusConnection* connection,
                                 DBusMessage* message) {
        if (dbus_message_is_method_call(message, kPropertiesInterface,
                                        "Get")) {
            return handleMenuGet(connection, message);
        }
        if (dbus_message_is_method_call(message, kPropertiesInterface,
                                        "GetAll")) {
            return handleMenuGetAll(connection, message);
        }

        if (dbus_message_is_method_call(message, kMenuInterface,
                                        "GetLayout")) {
            DBusMessage* reply = dbus_message_new_method_return(message);
            if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
            DBusMessageIter out;
            dbus_message_iter_init_append(reply, &out);
            dbus_uint32_t revision = revision_;
            dbus_message_iter_append_basic(&out, DBUS_TYPE_UINT32, &revision);
            appendMenuLayout(&out);
            dbus_connection_send(connection, reply, nullptr);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        if (dbus_message_is_method_call(message, kMenuInterface,
                                        "GetGroupProperties")) {
            DBusMessageIter args;
            std::vector<dbus_int32_t> ids;
            if (dbus_message_iter_init(message, &args)) {
                ids = readIds(&args);
            }
            if (ids.empty()) {
                ids = {kMenuIdShowHide, kMenuIdSettings, kMenuIdCheckUpdate,
                       kMenuIdSeparator, kMenuIdQuit};
            }

            DBusMessage* reply = dbus_message_new_method_return(message);
            if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
            DBusMessageIter out;
            dbus_message_iter_init_append(reply, &out);
            DBusMessageIter array;
            if (dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY,
                                                 "(ia{sv})", &array)) {
                for (dbus_int32_t id : ids) {
                    appendMenuProperties(&array, id);
                }
                dbus_message_iter_close_container(&out, &array);
            }
            dbus_connection_send(connection, reply, nullptr);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        if (dbus_message_is_method_call(message, kMenuInterface,
                                        "GetProperty")) {
            DBusMessageIter args;
            dbus_int32_t id = 0;
            const char* name = nullptr;
            if (!dbus_message_iter_init(message, &args) ||
                !readInt32Arg(&args, &id) || !dbus_message_iter_next(&args) ||
                !readStringArg(&args, &name)) {
                return replyError(connection, message,
                                  "org.freedesktop.DBus.Error.InvalidArgs",
                                  "expected item id and property name");
            }

            DBusMessage* reply = dbus_message_new_method_return(message);
            if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
            DBusMessageIter out;
            dbus_message_iter_init_append(reply, &out);
            if (!appendMenuPropertyByItem(&out, id, name)) {
                dbus_message_unref(reply);
                return replyError(
                    connection, message,
                    "org.freedesktop.DBus.Error.UnknownProperty", name);
            }
            dbus_connection_send(connection, reply, nullptr);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        if (dbus_message_is_method_call(message, kMenuInterface,
                                        "AboutToShow")) {
            DBusMessage* reply = dbus_message_new_method_return(message);
            if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
            DBusMessageIter out;
            dbus_message_iter_init_append(reply, &out);
            dbus_bool_t needsUpdate = FALSE;
            dbus_message_iter_append_basic(&out, DBUS_TYPE_BOOLEAN,
                                           &needsUpdate);
            dbus_connection_send(connection, reply, nullptr);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        if (dbus_message_is_method_call(message, kMenuInterface,
                                        "AboutToShowGroup") ||
            dbus_message_is_method_call(message, kMenuInterface,
                                        "EventGroup")) {
            const bool aboutToShow = dbus_message_is_method_call(
                message, kMenuInterface, "AboutToShowGroup");
            if (!aboutToShow) {
                // a(isvu): dispatch every click in the batch.
                DBusMessageIter args;
                if (dbus_message_iter_init(message, &args) &&
                    dbus_message_iter_get_arg_type(&args) ==
                        DBUS_TYPE_ARRAY) {
                    DBusMessageIter events;
                    dbus_message_iter_recurse(&args, &events);
                    while (dbus_message_iter_get_arg_type(&events) ==
                           DBUS_TYPE_STRUCT) {
                        DBusMessageIter event;
                        dbus_message_iter_recurse(&events, &event);
                        dbus_int32_t id = 0;
                        const char* eventId = nullptr;
                        if (readInt32Arg(&event, &id) &&
                            dbus_message_iter_next(&event) &&
                            readStringArg(&event, &eventId)) {
                            dispatchMenuEvent(id, eventId);
                        }
                        if (!dbus_message_iter_next(&events)) break;
                    }
                }
            }

            DBusMessage* reply = dbus_message_new_method_return(message);
            if (!reply) return DBUS_HANDLER_RESULT_NEED_MEMORY;
            DBusMessageIter out;
            dbus_message_iter_init_append(reply, &out);
            DBusMessageIter first;
            if (dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY, "i",
                                                 &first)) {
                dbus_message_iter_close_container(&out, &first);
            }
            if (aboutToShow) {
                DBusMessageIter second;
                if (dbus_message_iter_open_container(&out, DBUS_TYPE_ARRAY,
                                                     "i", &second)) {
                    dbus_message_iter_close_container(&out, &second);
                }
            }
            dbus_connection_send(connection, reply, nullptr);
            dbus_message_unref(reply);
            return DBUS_HANDLER_RESULT_HANDLED;
        }

        if (dbus_message_is_method_call(message, kMenuInterface, "Event")) {
            DBusMessageIter args;
            dbus_int32_t id = 0;
            const char* eventId = nullptr;
            if (dbus_message_iter_init(message, &args) &&
                readInt32Arg(&args, &id) && dbus_message_iter_next(&args) &&
                readStringArg(&args, &eventId)) {
                dispatchMenuEvent(id, eventId);
            }
            return replyEmpty(connection, message);
        }

        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    // Reply value for com.canonical.dbusmenu.GetProperty.
    bool appendMenuPropertyByItem(DBusMessageIter* parent, dbus_int32_t id,
                                  const char* name) const {
        DBusMessageIter variant;
        if (std::strcmp(name, "label") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = menuLabelFor(id);
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "enabled") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "b", &variant)) {
                return false;
            }
            dbus_bool_t value = id != kMenuIdSeparator ? TRUE : FALSE;
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "visible") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "b", &variant)) {
                return false;
            }
            dbus_bool_t value = TRUE;
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_BOOLEAN, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        if (std::strcmp(name, "type") == 0) {
            if (!dbus_message_iter_open_container(parent, DBUS_TYPE_VARIANT,
                                                  "s", &variant)) {
                return false;
            }
            const char* value = menuType(id);
            dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &value);
            return dbus_message_iter_close_container(parent, &variant);
        }
        return false;
    }

    static DBusHandlerResult itemMessageThunk(DBusConnection* connection,
                                              DBusMessage* message,
                                              void* data) {
        return static_cast<SniTray*>(data)->handleItem(connection, message);
    }

    static DBusHandlerResult menuMessageThunk(DBusConnection* connection,
                                              DBusMessage* message,
                                              void* data) {
        return static_cast<SniTray*>(data)->handleMenu(connection, message);
    }

    DBusConnection* connection_ = nullptr;
    DBusObjectPathVTable itemVtable_{};
    DBusObjectPathVTable menuVtable_{};
    TrayActions actions_{};
    std::string serviceName_;
    std::string title_ = "popterm";
    std::string tooltip_;
    std::string updateLabel_ = kMenuCheckUpdate;
    dbus_uint32_t revision_ = 1;
    bool visible_ = true;
    bool disconnectLogged_ = false;
};

#else  // !defined(POPTERM_HAVE_DBUS)

// Documented no-op used when libdbus-1 was not found at configure time. The
// interface stays fully usable (the App calls it unconditionally); it only
// logs once, on the first attempt to show the icon.

// TODO(linux-tray): implementing the real backend here needs these D-Bus
// interfaces (guarded by an optional libdbus-1 dependency, never required):
//   - org.kde.StatusNotifierItem at /StatusNotifierItem, reserved on the
//     session bus as org.kde.StatusNotifierItem-<pid>-1: Category, Id, Title,
//     Status, IconName/IconPixmap, ToolTip, Menu, ItemIsMenu, WindowId,
//     Activate/SecondaryActivate/ContextMenu/Scroll, NewTitle/NewToolTip/
//     NewStatus signals;
//   - com.canonical.dbusmenu at /MenuBar: GetLayout, GetGroupProperties,
//     GetProperty, Event, EventGroup, AboutToShow/AboutToShowGroup;
//   - org.kde.StatusNotifierWatcher at /StatusNotifierWatcher:
//     RegisterStatusNotifierItem, plus the host-registered signals for
//     re-registration after the panel restarts.
class NoopTray final : public ITray {
public:
    void setVisible(bool visible) override {
        if (!visible || logged_) return;
        logged_ = true;
        logInfo("tray: not available in this build (configured without "
                "libdbus-1); use the global hotkey or `popterm --toggle`");
    }

private:
    bool logged_ = false;
};

#endif  // defined(POPTERM_HAVE_DBUS)

}  // namespace

bool linuxTrayCompiledIn() {
#if defined(POPTERM_HAVE_DBUS)
    return true;
#else
    return false;
#endif
}

std::unique_ptr<ITray> createLinuxTray() {
#if defined(POPTERM_HAVE_DBUS)
    return std::make_unique<SniTray>();
#else
    return std::make_unique<NoopTray>();
#endif
}

}  // namespace pt
