// GlobalShortcuts portal backend: trigger spelling plus the real D-Bus
// handshake against a fake portal on a private session bus.
#include <SDL3/SDL.h>
#include <dbus/dbus.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/Hotkey.h"
#include "core/UniqueFd.h"
#include "platform/linux/LinuxGlobalShortcuts.h"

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

void appendVariantObjectPath(DBusMessageIter* dict, const char* key,
                             const char* value) {
    DBusMessageIter entry;
    if (!dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, nullptr,
                                          &entry)) {
        return;
    }
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    DBusMessageIter variant;
    if (dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "o",
                                         &variant)) {
        dbus_message_iter_append_basic(&variant, DBUS_TYPE_OBJECT_PATH, &value);
        dbus_message_iter_close_container(&entry, &variant);
    }
    dbus_message_iter_close_container(dict, &entry);
}

bool dictString(DBusMessageIter* dictIter, const char* want,
                std::string* out, bool* found) {
    *found = false;
    if (dbus_message_iter_get_arg_type(dictIter) != DBUS_TYPE_ARRAY) {
        return false;
    }
    DBusMessageIter array;
    dbus_message_iter_recurse(dictIter, &array);
    while (dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry;
        dbus_message_iter_recurse(&array, &entry);
        const char* key = nullptr;
        if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING) {
            dbus_message_iter_get_basic(&entry, &key);
        }
        if (dbus_message_iter_next(&entry) &&
            dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT) {
            DBusMessageIter value;
            dbus_message_iter_recurse(&entry, &value);
            const int type = dbus_message_iter_get_arg_type(&value);
            if (type == DBUS_TYPE_STRING || type == DBUS_TYPE_OBJECT_PATH) {
                const char* text = nullptr;
                dbus_message_iter_get_basic(&value, &text);
                if (key != nullptr && text != nullptr &&
                    std::strcmp(key, want) == 0) {
                    *out = text;
                    *found = true;
                    return true;
                }
            }
        }
        if (!dbus_message_iter_next(&array)) break;
    }
    return true;
}

std::string sanitizeSender(const char* uniqueName) {
    std::string out;
    if (uniqueName == nullptr) return out;
    const std::string_view view(uniqueName);
    size_t start = (!view.empty() && view.front() == ':') ? 1 : 0;
    for (size_t i = start; i < view.size(); ++i) {
        const char c = view[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    return out;
}

// Minimal org.freedesktop.portal.Desktop implementation on a private
// dbus-daemon. It records the client's arguments and answers with the same
// request paths and signals the real portal uses.
class FakePortal {
public:
    FakePortal() {
        rootVtable_.message_function = &FakePortal::rootThunk;
        sessionVtable_.message_function = &FakePortal::sessionThunk;
    }

    ~FakePortal() {
        clearPendingCreateReply();
        if (connection_ != nullptr) {
            dbus_connection_close(connection_);
            dbus_connection_unref(connection_);
            connection_ = nullptr;
        }
        if (daemonPid_ > 0) {
            kill(daemonPid_, SIGTERM);
            daemonPid_ = -1;
        }
        if (!socketPath_.empty()) ::unlink(socketPath_.c_str());
        if (!tempDir_.empty()) ::rmdir(tempDir_.c_str());
    }

    FakePortal(const FakePortal&) = delete;
    FakePortal& operator=(const FakePortal&) = delete;

    bool start() {
        if (!startDaemon()) return false;
        setenv("DBUS_SESSION_BUS_ADDRESS", address_.c_str(), 1);
        return connectService();
    }

    // Kills the private daemon and starts a fresh one on a new address,
    // reconnecting the fake portal so the client observes a real session-bus
    // disconnect and can only recover by reconnecting to the new address.
    bool restartBus() {
        clearPendingCreateReply();
        if (connection_ != nullptr) {
            dbus_connection_close(connection_);
            dbus_connection_unref(connection_);
            connection_ = nullptr;
        }
        if (daemonPid_ > 0) {
            kill(daemonPid_, SIGTERM);
            // Wait briefly for the old daemon to release the fixed socket path
            // so the replacement can bind the same address the client caches.
            for (int i = 0; i < 500; ++i) {
                if (kill(daemonPid_, 0) != 0) break;
                usleep(1000);
            }
            daemonPid_ = -1;
        }
        if (!startDaemon()) return false;
        setenv("DBUS_SESSION_BUS_ADDRESS", address_.c_str(), 1);
        return connectService();
    }

    void reset() {
        clearPendingCreateReply();
        createCalled = false;
        createCalls = 0;
        bindCalled = false;
        bindResponse = 0;
        errorCreate = false;
        responseBeforeReply = false;
        customBindReplyPath = false;
        objectPathSession = false;
        registeredAppId.clear();
        sessionPath.clear();
        shortcutId.clear();
        description.clear();
        preferredTrigger.clear();
        sessionClosed = false;
        wrongSession = false;
        includeShortcutsKey = true;
        boundShortcuts = {"toggle"};
        boundTriggerDescription = "<Super>Return";
    }

    void pump() {
        if (connection_ == nullptr) return;
        dbus_connection_read_write(connection_, 0);
        while (dbus_connection_dispatch(connection_) ==
               DBUS_DISPATCH_DATA_REMAINS) {
        }
    }

    void emitActivated(const char* id = "toggle",
                       const char* session = nullptr,
                       const char* activationToken = nullptr,
                       bool includeOptions = true,
                       bool activationTokenWrongType = false) {
        if (connection_ == nullptr) return;
        const std::string sessionPath =
            session != nullptr ? session : this->sessionPath;
        DBusMessage* message = dbus_message_new_signal(
            "/org/freedesktop/portal/desktop",
            "org.freedesktop.portal.GlobalShortcuts", "Activated");
        if (message == nullptr) return;
        DBusMessageIter args;
        dbus_message_iter_init_append(message, &args);
        const char* sessionArg = sessionPath.c_str();
        const char* idArg = id;
        const dbus_uint64_t timestamp = 1234;
        dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH,
                                       &sessionArg);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &idArg);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT64, &timestamp);
        if (includeOptions) {
            DBusMessageIter options;
            if (dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY,
                                                 "{sv}", &options)) {
                if (activationToken != nullptr) {
                    DBusMessageIter entry;
                    if (dbus_message_iter_open_container(
                            &options, DBUS_TYPE_DICT_ENTRY, nullptr, &entry)) {
                        const char* key = "activation_token";
                        dbus_message_iter_append_basic(
                            &entry, DBUS_TYPE_STRING, &key);
                        DBusMessageIter value;
                        if (activationTokenWrongType) {
                            if (dbus_message_iter_open_container(
                                    &entry, DBUS_TYPE_VARIANT, "i", &value)) {
                                const dbus_int32_t bad = 7;
                                dbus_message_iter_append_basic(
                                    &value, DBUS_TYPE_INT32, &bad);
                                dbus_message_iter_close_container(&entry,
                                                                  &value);
                            }
                        } else if (dbus_message_iter_open_container(
                                       &entry, DBUS_TYPE_VARIANT, "s",
                                       &value)) {
                            dbus_message_iter_append_basic(
                                &value, DBUS_TYPE_STRING, &activationToken);
                            dbus_message_iter_close_container(&entry, &value);
                        }
                        dbus_message_iter_close_container(&options, &entry);
                    }
                }
                dbus_message_iter_close_container(&args, &options);
            }
        }
        dbus_connection_send(connection_, message, nullptr);
        dbus_connection_flush(connection_);
        dbus_message_unref(message);
    }

    bool createCalled = false;
    int createCalls = 0;
    bool bindCalled = false;
    dbus_uint32_t bindResponse = 0;
    bool errorCreate = false;
    // CreateSession emits Response first and delays its method reply until
    // BindShortcuts arrives, after the BindShortcuts reply.
    bool responseBeforeReply = false;
    // BindShortcuts answers with a portal-chosen request path instead of the
    // predictable one derived from handle_token.
    bool customBindReplyPath = false;
    // session_handle uses variant type 'o' instead of 's'.
    bool objectPathSession = false;
    bool sessionClosed = false;
    bool wrongSession = false;
    std::string registeredAppId;
    std::string sessionPath;
    std::string shortcutId;
    std::string description;
    std::string preferredTrigger;
    bool includeShortcutsKey = true;
    std::vector<std::string> boundShortcuts{"toggle"};
    std::string boundTriggerDescription = "<Super>Return";

private:
    bool connectService() {
        DBusError error;
        dbus_error_init(&error);
        connection_ = dbus_connection_open_private(address_.c_str(), &error);
        if (connection_ == nullptr) {
            dbus_error_free(&error);
            return false;
        }
        dbus_connection_set_exit_on_disconnect(connection_, FALSE);
        if (!dbus_bus_register(connection_, &error)) {
            dbus_error_free(&error);
            return false;
        }
        const int reply = dbus_bus_request_name(
            connection_, "org.freedesktop.portal.Desktop",
            DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
        if (reply != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER) {
            dbus_error_free(&error);
            return false;
        }
        if (!dbus_connection_register_object_path(
                connection_, "/org/freedesktop/portal/desktop", &rootVtable_,
                this)) {
            return false;
        }
        if (!dbus_connection_register_fallback(
                connection_, "/org/freedesktop/portal/desktop/session",
                &sessionVtable_, this)) {
            return false;
        }
        return true;
    }

    static DBusHandlerResult rootThunk(DBusConnection* connection,
                                       DBusMessage* message, void* data) {
        return static_cast<FakePortal*>(data)->handleRoot(connection, message);
    }

    static DBusHandlerResult sessionThunk(DBusConnection* connection,
                                          DBusMessage* message, void* data) {
        return static_cast<FakePortal*>(data)->handleSession(connection,
                                                             message);
    }

    bool startDaemon() {
        if (socketPath_.empty()) {
            char tmpl[] = "/tmp/popterm-portal-XXXXXX";
            char* dir = ::mkdtemp(tmpl);
            if (dir == nullptr) return false;
            tempDir_ = dir;
            socketPath_ = tempDir_ + "/bus";
            address_ = "unix:path=" + socketPath_;
        }
        ::unlink(socketPath_.c_str());
        const std::string addressArg = "--address=" + address_;
        int fds[2];
        if (pipe(fds) != 0) return false;
        UniqueFd readEnd(fds[0]);
        UniqueFd writeEnd(fds[1]);
        const pid_t child = fork();
        if (child < 0) return false;
        if (child == 0) {
            readEnd.reset();
            if (dup2(writeEnd.get(), STDOUT_FILENO) < 0) _exit(127);
            writeEnd.reset();
            execlp("dbus-daemon", "dbus-daemon", "--session", "--fork",
                   "--print-address=1", "--print-pid=1", addressArg.c_str(),
                   static_cast<char*>(nullptr));
            _exit(127);
        }
        writeEnd.reset();
        std::string output;
        char buffer[256];
        ssize_t got = 0;
        while ((got = read(readEnd.get(), buffer, sizeof(buffer))) > 0) {
            output.append(buffer, static_cast<size_t>(got));
        }
        readEnd.reset();
        int status = 0;
        waitpid(child, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return false;
        const size_t newline = output.find('\n');
        if (newline == std::string::npos) return false;
        const size_t second = output.find('\n', newline + 1);
        if (second == std::string::npos) return false;
        // Keep the fixed unix:path address without the daemon's per-run guid:
        // the client caches the bus address, and a restarted daemon must be
        // reachable at the same address.
        daemonPid_ = static_cast<pid_t>(
            std::strtol(output.substr(newline + 1, second - newline - 1).c_str(),
                        nullptr, 10));
        return !address_.empty() && daemonPid_ > 0;
    }

    DBusHandlerResult handleRoot(DBusConnection* connection,
                                 DBusMessage* message) {
        if (dbus_message_is_method_call(
                message, "org.freedesktop.host.portal.Registry", "Register")) {
            DBusMessageIter args;
            if (dbus_message_iter_init(message, &args) &&
                dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING) {
                const char* appId = nullptr;
                dbus_message_iter_get_basic(&args, &appId);
                if (appId != nullptr) registeredAppId = appId;
            }
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(
                message, "org.freedesktop.portal.GlobalShortcuts",
                "CreateSession")) {
            createCalled = true;
            ++createCalls;
            DBusMessageIter args;
            const bool hasArgs =
                dbus_message_iter_init(message, &args) &&
                dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_ARRAY;
            std::string handleToken;
            std::string sessionToken;
            bool handleFound = false;
            bool sessionFound = false;
            if (hasArgs) {
                dictString(&args, "handle_token", &handleToken,
                           &handleFound);
                dictString(&args, "session_handle_token", &sessionToken,
                           &sessionFound);
            }
            if (!handleFound || !sessionFound) {
                sendError(connection, message, "invalid CreateSession options");
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            const std::string sender =
                sanitizeSender(dbus_message_get_sender(message));
            const std::string requestPath =
                "/org/freedesktop/portal/desktop/request/" + sender + "/" +
                handleToken;
            sessionPath =
                "/org/freedesktop/portal/desktop/session/" + sender + "/" +
                sessionToken;
            if (errorCreate) {
                sendError(connection, message, "fake CreateSession failure");
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            if (responseBeforeReply) {
                pendingCreateReply_ = dbus_message_ref(message);
                pendingCreateReplyPath_ = requestPath;
                emitResponse(connection, requestPath, 0, sessionPath);
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            sendRequestReply(connection, message, requestPath);
            emitResponse(connection, requestPath, 0, sessionPath);
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        if (dbus_message_is_method_call(
                message, "org.freedesktop.portal.GlobalShortcuts",
                "BindShortcuts")) {
            bindCalled = true;
            DBusMessageIter args;
            if (!dbus_message_iter_init(message, &args)) {
                sendError(connection, message, "invalid BindShortcuts args");
                return DBUS_HANDLER_RESULT_HANDLED;
            }
            if (dbus_message_iter_get_arg_type(&args) ==
                DBUS_TYPE_OBJECT_PATH) {
                const char* path = nullptr;
                dbus_message_iter_get_basic(&args, &path);
                if (path != nullptr) wrongSession = sessionPath != path;
            }
            std::string bindToken;
            if (dbus_message_iter_next(&args) &&
                dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_ARRAY) {
                DBusMessageIter shortcuts;
                dbus_message_iter_recurse(&args, &shortcuts);
                if (dbus_message_iter_get_arg_type(&shortcuts) ==
                    DBUS_TYPE_STRUCT) {
                    DBusMessageIter shortcut;
                    dbus_message_iter_recurse(&shortcuts, &shortcut);
                    if (dbus_message_iter_get_arg_type(&shortcut) ==
                        DBUS_TYPE_STRING) {
                        const char* id = nullptr;
                        dbus_message_iter_get_basic(&shortcut, &id);
                        if (id != nullptr) shortcutId = id;
                    }
                    if (dbus_message_iter_next(&shortcut) &&
                        dbus_message_iter_get_arg_type(&shortcut) ==
                            DBUS_TYPE_ARRAY) {
                        bool found = false;
                        dictString(&shortcut, "description", &description,
                                   &found);
                        found = false;
                        dictString(&shortcut, "preferred_trigger",
                                   &preferredTrigger, &found);
                    }
                }
            }
            if (dbus_message_iter_next(&args) &&
                dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_STRING) {
                // parent_window; empty is valid.
            }
            if (dbus_message_iter_next(&args) &&
                dbus_message_iter_get_arg_type(&args) == DBUS_TYPE_ARRAY) {
                bool found = false;
                dictString(&args, "handle_token", &bindToken, &found);
                if (!found) bindToken.clear();
            }
            const std::string sender =
                sanitizeSender(dbus_message_get_sender(message));
            const std::string requestPath =
                customBindReplyPath
                    ? "/org/freedesktop/portal/desktop/request/custom/bind"
                    : "/org/freedesktop/portal/desktop/request/" + sender +
                          "/" + bindToken;
            if (pendingCreateReply_ != nullptr) {
                // BindShortcuts method reply, then the late CreateSession
                // method reply, then the BindShortcuts Response: the old
                // phase-based dispatch mistook the late CreateSession reply
                // for the BindShortcuts reply path.
                sendRequestReply(connection, message, requestPath);
                sendRequestReply(connection, pendingCreateReply_,
                                 pendingCreateReplyPath_);
                clearPendingCreateReply();
                emitResponse(connection, requestPath, bindResponse, {}, true);
            } else {
                sendRequestReply(connection, message, requestPath);
                emitResponse(connection, requestPath, bindResponse, {}, true);
            }
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    DBusHandlerResult handleSession(DBusConnection* connection,
                                    DBusMessage* message) {
        if (dbus_message_is_method_call(message,
                                        "org.freedesktop.portal.Session",
                                        "Close")) {
            sessionClosed = true;
            if (!dbus_message_get_no_reply(message)) {
                sendRequestReply(connection, message, {});
            }
            return DBUS_HANDLER_RESULT_HANDLED;
        }
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    void sendRequestReply(DBusConnection* connection, DBusMessage* call,
                          const std::string& path) {
        DBusMessage* reply = dbus_message_new_method_return(call);
        if (reply == nullptr) return;
        if (!path.empty()) {
            const char* objectPath = path.c_str();
            dbus_message_append_args(reply, DBUS_TYPE_OBJECT_PATH,
                                     &objectPath, DBUS_TYPE_INVALID);
        }
        dbus_connection_send(connection, reply, nullptr);
        dbus_connection_flush(connection);
        dbus_message_unref(reply);
    }

    void clearPendingCreateReply() {
        if (pendingCreateReply_ != nullptr) {
            dbus_message_unref(pendingCreateReply_);
            pendingCreateReply_ = nullptr;
        }
        pendingCreateReplyPath_.clear();
    }

    void sendError(DBusConnection* connection, DBusMessage* call,
                   const char* text) {
        DBusMessage* error = dbus_message_new_error(
            call, "org.freedesktop.DBus.Error.Failed", text);
        if (error == nullptr) return;
        dbus_connection_send(connection, error, nullptr);
        dbus_connection_flush(connection);
        dbus_message_unref(error);
    }

    void appendBoundShortcuts(DBusMessageIter* results) {
        DBusMessageIter entry;
        if (!dbus_message_iter_open_container(results, DBUS_TYPE_DICT_ENTRY,
                                              nullptr, &entry)) {
            return;
        }
        const char* key = "shortcuts";
        bool ok = dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
        DBusMessageIter variant;
        if (ok &&
            dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT,
                                             "a(sa{sv})", &variant)) {
            DBusMessageIter array;
            if (dbus_message_iter_open_container(&variant, DBUS_TYPE_ARRAY,
                                                 "(sa{sv})", &array)) {
                for (const std::string& id : boundShortcuts) {
                    DBusMessageIter shortcut;
                    if (!dbus_message_iter_open_container(
                            &array, DBUS_TYPE_STRUCT, nullptr, &shortcut)) {
                        break;
                    }
                    const char* idArg = id.c_str();
                    dbus_message_iter_append_basic(&shortcut, DBUS_TYPE_STRING,
                                                   &idArg);
                    DBusMessageIter properties;
                    if (dbus_message_iter_open_container(
                            &shortcut, DBUS_TYPE_ARRAY, "{sv}", &properties)) {
                        if (!boundTriggerDescription.empty()) {
                            appendVariantString(
                                &properties, "trigger_description",
                                boundTriggerDescription.c_str());
                        }
                        dbus_message_iter_close_container(&shortcut,
                                                          &properties);
                    }
                    dbus_message_iter_close_container(&array, &shortcut);
                }
                dbus_message_iter_close_container(&variant, &array);
            }
            dbus_message_iter_close_container(&entry, &variant);
        }
        dbus_message_iter_close_container(results, &entry);
    }

    void emitResponse(DBusConnection* connection,
                      const std::string& requestPath, dbus_uint32_t code,
                      const std::string& session,
                      bool bindResults = false) {
        DBusMessage* message = dbus_message_new_signal(
            requestPath.c_str(), "org.freedesktop.portal.Request",
            "Response");
        if (message == nullptr) return;
        DBusMessageIter args;
        dbus_message_iter_init_append(message, &args);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &code);
        DBusMessageIter results;
        if (dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}",
                                             &results)) {
            if (code == 0 && !session.empty()) {
                if (objectPathSession) {
                    appendVariantObjectPath(&results, "session_handle",
                                            session.c_str());
                } else {
                    appendVariantString(&results, "session_handle",
                                        session.c_str());
                }
            }
            if (code == 0 && bindResults && includeShortcutsKey) {
                appendBoundShortcuts(&results);
            }
            dbus_message_iter_close_container(&args, &results);
        }
        dbus_connection_send(connection, message, nullptr);
        dbus_connection_flush(connection);
        dbus_message_unref(message);
    }

    std::string address_;
    std::string tempDir_;
    std::string socketPath_;
    pid_t daemonPid_ = -1;
    DBusConnection* connection_ = nullptr;
    DBusMessage* pendingCreateReply_ = nullptr;
    std::string pendingCreateReplyPath_;
    DBusObjectPathVTable rootVtable_{};
    DBusObjectPathVTable sessionVtable_{};
};

bool pumpUntil(LinuxPortalHotkey& portal, FakePortal& fake,
               const std::function<bool()>& done, int maxIterations = 2000) {
    for (int i = 0; i < maxIterations; ++i) {
        portal.poll();
        fake.pump();
        if (done()) return true;
        usleep(1000);
    }
    return false;
}

void pumpFor(LinuxPortalHotkey& portal, FakePortal& fake, int iterations) {
    for (int i = 0; i < iterations; ++i) {
        portal.poll();
        fake.pump();
        usleep(1000);
    }
}

void testTriggerFormatting() {
    auto expectTrigger = [](const char* text, const char* expected) {
        HotkeySpec spec;
        std::string err;
        CHECK(parseHotkey(text, &spec, &err));
        Result<std::string> trigger = portalTriggerFromHotkey(spec);
        CHECK(trigger.has_value());
        if (trigger) CHECK(*trigger == expected);
    };

    expectTrigger("super+return", "<Super>Return");
    expectTrigger("ctrl+shift+grave", "<Shift><Control>grave");
    expectTrigger("alt+f10", "<Alt>F10");
    expectTrigger("super+pageup", "<Super>Page_Up");
    expectTrigger("super+plus", "<Super>plus");
    expectTrigger("meta+0", "<Super>0");

    HotkeySpec unsupported;
    unsupported.key = SDLK_KP_ENTER;
    CHECK(!portalTriggerFromHotkey(unsupported).has_value());
    HotkeySpec disabled;
    CHECK(!portalTriggerFromHotkey(disabled).has_value());
}

void testPortalHandshake(FakePortal& fake) {
    fake.reset();
    LinuxPortalHotkey portal;
    int activations = 0;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(portal.isRegistered());

    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    CHECK(fake.registeredAppId == "popterm");
    CHECK(fake.shortcutId == "toggle");
    CHECK(fake.description == "Show or hide popterm");
    CHECK(fake.preferredTrigger == "<Super>Return");
    CHECK(!fake.wrongSession);
    CHECK(fake.bindResponse == 0);

    pumpFor(portal, fake, 20);
    CHECK(portal.isRegistered());
    CHECK(activations == 0);
    // The D-Bus connection exposes a wake descriptor so the main loop does not
    // poll the portal; a bound session has no timed work.
    CHECK(!portal.eventFds().empty());
    CHECK(!portal.nextTimeoutMs().has_value());

    fake.emitActivated();
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));

    // Another shortcut id, and another session, must not invoke the callback.
    fake.emitActivated("other");
    pumpFor(portal, fake, 20);
    CHECK(activations == 1);
    fake.emitActivated("toggle", "/org/freedesktop/portal/desktop/session/"
                                 "wrong/session");
    pumpFor(portal, fake, 20);
    CHECK(activations == 1);

    portal.unregister();
    CHECK(!portal.isRegistered());
    CHECK(portal.eventFds().empty());
    CHECK(!portal.nextTimeoutMs().has_value());
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

void testCancelledBinding(FakePortal& fake) {
    fake.reset();
    fake.bindResponse = 1;
    LinuxPortalHotkey portal;
    int activations = 0;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
    CHECK(!portal.isRegistered());
    fake.emitActivated();
    pumpFor(portal, fake, 20);
    CHECK(activations == 0);
}

void testCreateErrorAndRecovery(FakePortal& fake) {
    fake.reset();
    fake.errorCreate = true;
    LinuxPortalHotkey portal;
    int activations = 0;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("ctrl+alt+space", &spec, &err));
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.createCalled; }));
    pumpFor(portal, fake, 20);
    CHECK(!fake.sessionClosed);
    CHECK(!portal.isRegistered());
    CHECK(activations == 0);

    fake.reset();
    // A failed registration must not be treated as active on the next attempt.
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(portal.isRegistered());
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    CHECK(fake.preferredTrigger == "<Control><Alt>space");
    pumpFor(portal, fake, 20);
    CHECK(activations == 0);
    fake.emitActivated();
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));
    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

void testResponseBeforeReplyAndObjectPathSession(FakePortal& fake) {
    fake.reset();
    fake.responseBeforeReply = true;
    fake.customBindReplyPath = true;
    fake.objectPathSession = true;

    LinuxPortalHotkey portal;
    int activations = 0;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    pumpFor(portal, fake, 20);
    CHECK(portal.isRegistered());

    fake.emitActivated();
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));

    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

void testReregistrationClosesOldSession(FakePortal& fake) {
    fake.reset();
    LinuxPortalHotkey portal;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(spec, [](std::string_view) {}, &err));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    pumpFor(portal, fake, 10);
    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));

    fake.reset();
    CHECK(parseHotkey("super+grave", &spec, &err));
    CHECK(portal.registerHotkey(spec, [](std::string_view) {}, &err));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    CHECK(fake.preferredTrigger == "<Super>grave");
    portal.unregister();
}

void testRetryPolicy() {
    CHECK(kPortalMaxAttempts == 6);
    CHECK(portalRetryDelayMs(0) == 3000);
    CHECK(portalRetryDelayMs(1) == 6000);
    CHECK(portalRetryDelayMs(2) == 12000);
    CHECK(portalRetryDelayMs(3) == 24000);
    CHECK(portalRetryDelayMs(4) == 30000);
    // The backoff is bounded even for out-of-range indices.
    CHECK(portalRetryDelayMs(5) == 30000);
    CHECK(portalRetryDelayMs(-1) == 3000);
}

void testAutoRetryAfterAsyncFailure(FakePortal& fake) {
    fake.reset();
    fake.errorCreate = true;
    int64_t nowMs = 0;
    LinuxPortalHotkey portal([&nowMs]() { return nowMs; });
    int activations = 0;
    std::string lastToken;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.state() == HotkeyState::Idle);
    CHECK(portal.registerHotkey(
        spec,
        [&activations, &lastToken](std::string_view token) {
            ++activations;
            lastToken.assign(token);
        },
        &err));
    CHECK(portal.state() == HotkeyState::Pending);
    CHECK(portal.status().attemptsMade == 1);
    CHECK(portal.status().maxAttempts == kPortalMaxAttempts);
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Retrying;
    }));
    CHECK(!portal.isRegistered());
    CHECK(fake.createCalls == 1);
    CHECK(portal.status().attemptsMade == 1);
    // The retry timer is exposed as a one-shot deadline, not a poll interval.
    const std::optional<int64_t> retryTimeout = portal.nextTimeoutMs();
    CHECK(retryTimeout.has_value());
    if (retryTimeout) {
        CHECK(*retryTimeout == portalRetryDelayMs(0));
    }
    // WaitingRetry is driven by the timer, not by the kept bus descriptor:
    // exposing it without draining in poll() would spin the main loop.
    CHECK(portal.eventFds().empty());

    // The retry waits for the first backoff slot.
    nowMs = portalRetryDelayMs(0) - 1;
    pumpFor(portal, fake, 20);
    CHECK(fake.createCalls == 1);
    CHECK(portal.state() == HotkeyState::Retrying);

    // Let the retry succeed; the same callback and spec are still alive.
    fake.errorCreate = false;
    fake.bindCalled = false;
    nowMs = portalRetryDelayMs(0);
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Bound;
    }));
    CHECK(portal.isRegistered());
    CHECK(fake.createCalls == 2);
    CHECK(fake.bindCalled);
    CHECK(portal.status().attemptsMade == 2);
    CHECK(!portal.nextTimeoutMs().has_value());
    CHECK(fake.registeredAppId == "popterm");
    fake.emitActivated("toggle", nullptr, "retry-token");
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));
    CHECK(lastToken == "retry-token");
    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

void testAutoRetryAfterUserCancel(FakePortal& fake) {
    fake.reset();
    fake.bindResponse = 1;
    int64_t nowMs = 0;
    LinuxPortalHotkey portal([&nowMs]() { return nowMs; });
    int activations = 0;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("ctrl+alt+space", &spec, &err));
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Retrying;
    }));
    CHECK(fake.bindCalled);
    CHECK(fake.createCalls == 1);
    CHECK(!portal.isRegistered());
    CHECK(portal.status().attemptsMade == 1);

    fake.bindResponse = 0;
    fake.bindCalled = false;
    nowMs = portalRetryDelayMs(0);
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Bound;
    }));
    CHECK(portal.isRegistered());
    CHECK(fake.createCalls == 2);
    CHECK(fake.bindCalled);
    CHECK(portal.status().attemptsMade == 2);
    fake.emitActivated();
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));
    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

void testRetryExhaustionAndManualReload(FakePortal& fake) {
    fake.reset();
    fake.errorCreate = true;
    int64_t nowMs = 0;
    LinuxPortalHotkey portal([&nowMs]() { return nowMs; });
    int activations = 0;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));

    for (int attempt = 1; attempt <= kPortalMaxAttempts; ++attempt) {
        CHECK(pumpUntil(portal, fake, [&fake, attempt]() {
            return fake.createCalls == attempt;
        }));
        if (attempt == kPortalMaxAttempts) {
            CHECK(pumpUntil(portal, fake, [&portal]() {
                return portal.state() == HotkeyState::Failed;
            }));
        } else {
            CHECK(pumpUntil(portal, fake, [&portal]() {
                return portal.state() == HotkeyState::Retrying;
            }));
            CHECK(!portal.isRegistered());
            nowMs += portalRetryDelayMs(attempt - 1) - 1;
            pumpFor(portal, fake, 5);
            CHECK(fake.createCalls == attempt);
            nowMs += 1;
        }
    }
    CHECK(fake.createCalls == kPortalMaxAttempts);
    CHECK(portal.state() == HotkeyState::Failed);
    CHECK(!portal.isRegistered());
    CHECK(portal.status().attemptsMade == kPortalMaxAttempts);

    // Exhaustion is terminal: advancing the clock does not spawn more tries.
    nowMs += 1000000;
    pumpFor(portal, fake, 30);
    CHECK(fake.createCalls == kPortalMaxAttempts);
    CHECK(portal.state() == HotkeyState::Failed);

    // Manual reload/re-register starts a fresh cycle.
    fake.errorCreate = false;
    fake.reset();
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(portal.state() == HotkeyState::Pending);
    CHECK(portal.status().attemptsMade == 1);
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Bound;
    }));
    CHECK(portal.isRegistered());
    fake.emitActivated();
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));
    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

void testUnregisterAndReregisterCancelRetry(FakePortal& fake) {
    fake.reset();
    fake.errorCreate = true;
    int64_t nowMs = 0;
    LinuxPortalHotkey portal([&nowMs]() { return nowMs; });
    int activations = 0;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Retrying;
    }));
    CHECK(fake.createCalls == 1);

    portal.unregister();
    CHECK(portal.state() == HotkeyState::Idle);
    CHECK(portal.status().attemptsMade == 0);
    CHECK(portal.status().maxAttempts == 0);
    nowMs += 1000000;
    pumpFor(portal, fake, 20);
    CHECK(fake.createCalls == 1);
    CHECK(portal.state() == HotkeyState::Idle);

    // Re-registering with a changed hotkey cancels the old retry timer and
    // starts a clean cycle for the new spec.
    fake.reset();
    fake.errorCreate = true;
    nowMs = 0;
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Retrying;
    }));
    CHECK(fake.createCalls == 1);

    fake.errorCreate = false;
    fake.bindCalled = false;
    HotkeySpec changed;
    CHECK(parseHotkey("ctrl+alt+grave", &changed, &err));
    CHECK(portal.registerHotkey(
        changed, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(portal.state() == HotkeyState::Pending);
    CHECK(portal.status().attemptsMade == 1);
    CHECK(portal.status().maxAttempts == kPortalMaxAttempts);
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Bound;
    }));
    CHECK(fake.preferredTrigger == "<Control><Alt>grave");
    CHECK(fake.createCalls == 2);

    // The cancelled retry timer does not fire after the new registration.
    nowMs += 1000000;
    pumpFor(portal, fake, 20);
    CHECK(fake.createCalls == 2);
    CHECK(portal.state() == HotkeyState::Bound);
    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

void testAutoRetryAfterBusDisconnect(FakePortal& fake) {
    fake.reset();
    int64_t nowMs = 0;
    LinuxPortalHotkey portal([&nowMs]() { return nowMs; });
    int activations = 0;
    std::string lastToken;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(
        spec,
        [&activations, &lastToken](std::string_view token) {
            ++activations;
            lastToken.assign(token);
        },
        &err));
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Bound;
    }));
    fake.emitActivated("toggle", nullptr, "before-disconnect");
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));

    CHECK(fake.restartBus());
    fake.reset();
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Retrying;
    }));
    CHECK(!portal.isRegistered());
    CHECK(portal.status().attemptsMade == 1);

    nowMs = portalRetryDelayMs(0);
    CHECK(pumpUntil(portal, fake, [&portal]() {
        return portal.state() == HotkeyState::Bound;
    }));
    CHECK(portal.isRegistered());
    CHECK(fake.bindCalled);
    CHECK(fake.createCalls == 1);
    fake.emitActivated("toggle", nullptr, "after-reconnect");
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 2;
    }));
    CHECK(lastToken == "after-reconnect");
    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

}  // namespace

void testBindResultValidation(FakePortal& fake) {
    auto expectRejected = [&](const char* label, auto setup) {
        fake.reset();
        setup();
        LinuxPortalHotkey portal;
        int activations = 0;
        HotkeySpec spec;
        std::string err;
        const bool parsed = parseHotkey("super+return", &spec, &err);
        if (!parsed) {
            std::fprintf(stderr, "%s: parseHotkey failed\n", label);
            ++gFailures;
            return;
        }
        if (!portal.registerHotkey(
                spec, [&activations](std::string_view) { ++activations; }, &err)) {
            std::fprintf(stderr, "%s: registerHotkey failed: %s\n", label,
                         err.c_str());
            ++gFailures;
            return;
        }
        if (!pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; })) {
            std::fprintf(stderr, "%s: BindShortcuts never arrived\n", label);
            ++gFailures;
            return;
        }
        if (!pumpUntil(portal, fake,
                       [&fake]() { return fake.sessionClosed; })) {
            std::fprintf(stderr, "%s: failed binding left session open\n",
                         label);
            ++gFailures;
        }
        pumpFor(portal, fake, 20);
        CHECK(!portal.isRegistered());
        fake.emitActivated();
        pumpFor(portal, fake, 20);
        CHECK(activations == 0);
    };

    expectRejected("empty shortcuts", [&fake]() {
        fake.boundShortcuts.clear();
    });
    expectRejected("other shortcut id only", [&fake]() {
        fake.boundShortcuts = {"other"};
    });
    expectRejected("no shortcuts key", [&fake]() {
        fake.includeShortcutsKey = false;
    });
    expectRejected("toggle plus unexpected id", [&fake]() {
        fake.boundShortcuts = {"toggle", "other"};
    });

    // A failed bind leaves the portal ready to retry on the next config reload.
    fake.reset();
    fake.boundShortcuts.clear();
    LinuxPortalHotkey portal;
    int activations = 0;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
    pumpFor(portal, fake, 20);
    CHECK(!portal.isRegistered());

    fake.reset();
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(portal.isRegistered());
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    pumpFor(portal, fake, 20);
    CHECK(portal.isRegistered());
    fake.emitActivated();
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));
    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

void testActivatedActivationToken(FakePortal& fake) {
    fake.reset();
    LinuxPortalHotkey portal;
    int activations = 0;
    std::string lastToken = "stale";
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(
        spec,
        [&activations, &lastToken](std::string_view token) {
            ++activations;
            lastToken.assign(token);
        },
        &err));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    pumpFor(portal, fake, 20);
    CHECK(portal.isRegistered());

    fake.emitActivated("toggle", nullptr, "portal-token-1");
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));
    CHECK(lastToken == "portal-token-1");

    // Empty options dictionary: callback still fires with no token.
    lastToken = "stale";
    fake.emitActivated();
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 2;
    }));
    CHECK(lastToken.empty());

    // A non-string activation_token value is treated as absent.
    lastToken = "stale";
    fake.emitActivated("toggle", nullptr, "ignored", true, true);
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 3;
    }));
    CHECK(lastToken.empty());

    // An empty string token is passed through as empty.
    lastToken = "stale";
    fake.emitActivated("toggle", nullptr, "");
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 4;
    }));
    CHECK(lastToken.empty());

    // Activated without an options argument still fires the callback.
    lastToken = "stale";
    fake.emitActivated("toggle", nullptr, nullptr, false);
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 5;
    }));
    CHECK(lastToken.empty());

    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

void testBindResultWithReboundTrigger(FakePortal& fake) {
    fake.reset();
    fake.boundShortcuts = {"toggle"};
    fake.boundTriggerDescription = "<Super>grave";

    LinuxPortalHotkey portal;
    int activations = 0;
    HotkeySpec spec;
    std::string err;
    CHECK(parseHotkey("super+return", &spec, &err));
    CHECK(portal.registerHotkey(
        spec, [&activations](std::string_view) { ++activations; }, &err));
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.bindCalled; }));
    pumpFor(portal, fake, 20);
    CHECK(portal.isRegistered());

    fake.emitActivated();
    CHECK(pumpUntil(portal, fake, [&activations]() {
        return activations == 1;
    }));

    portal.unregister();
    CHECK(pumpUntil(portal, fake, [&fake]() { return fake.sessionClosed; }));
}

int main() {
    testTriggerFormatting();
    testRetryPolicy();

    FakePortal fake;
    if (!fake.start()) {
        std::fprintf(stderr, "skipping portal tests: cannot start dbus-daemon\n");
        return 77;
    }
    testPortalHandshake(fake);
    testCancelledBinding(fake);
    testCreateErrorAndRecovery(fake);
    testReregistrationClosesOldSession(fake);
    testResponseBeforeReplyAndObjectPathSession(fake);
    testActivatedActivationToken(fake);
    testBindResultValidation(fake);
    testBindResultWithReboundTrigger(fake);
    testAutoRetryAfterAsyncFailure(fake);
    testAutoRetryAfterUserCancel(fake);
    testRetryExhaustionAndManualReload(fake);
    testUnregisterAndReregisterCancelRetry(fake);
    testAutoRetryAfterBusDisconnect(fake);

    if (gFailures) {
        std::fprintf(stderr, "%d test(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
