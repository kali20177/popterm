// Linux desktop notifications: Notify payload against a fake
// org.freedesktop.Notifications daemon on a private session bus, plus the
// no-daemon fallback that lets the caller flash the window instead.
#include <dbus/dbus.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "core/AppIdentity.h"
#include "core/Result.h"
#include "core/UniqueFd.h"
#include "platform/linux/LinuxNotifications.h"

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

struct NotifyCall {
    bool received = false;
    std::string signature;
    std::string appName;
    std::string appIcon;
    std::string summary;
    std::string body;
    int actionsCount = 0;
    int hintsCount = 0;
    int desktopEntryType = DBUS_TYPE_INVALID;
    std::string desktopEntry;
    dbus_int32_t expireTimeout = 0;
};

Result<std::string> readStringArg(DBusMessageIter* iter) {
    if (dbus_message_iter_get_arg_type(iter) != DBUS_TYPE_STRING) {
        return fail("expected string argument");
    }
    const char* value = nullptr;
    dbus_message_iter_get_basic(iter, &value);
    return std::string(value != nullptr ? value : "");
}

// Minimal notification daemon. It records the last Notify call and replies;
// the service name is owned only between ownService() and releaseService() so
// the no-daemon path can be exercised on the same bus connection.
class FakeNotifications {
public:
    FakeNotifications() {
        vtable_.message_function = &FakeNotifications::messageThunk;
    }

    ~FakeNotifications() {
        if (connection_ != nullptr) {
            dbus_connection_close(connection_);
            dbus_connection_unref(connection_);
            connection_ = nullptr;
        }
        if (daemonPid_ > 0) {
            kill(daemonPid_, SIGTERM);
            daemonPid_ = -1;
        }
    }

    FakeNotifications(const FakeNotifications&) = delete;
    FakeNotifications& operator=(const FakeNotifications&) = delete;

    bool start() {
        if (!startDaemon()) return false;
        setenv("DBUS_SESSION_BUS_ADDRESS", address_.c_str(), 1);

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
        if (!dbus_connection_register_object_path(
                connection_, "/org/freedesktop/Notifications", &vtable_,
                this)) {
            return false;
        }
        return true;
    }

    bool ownService() {
        DBusError error;
        dbus_error_init(&error);
        const int reply = dbus_bus_request_name(
            connection_, "org.freedesktop.Notifications",
            DBUS_NAME_FLAG_DO_NOT_QUEUE, &error);
        const bool primary = reply == DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER;
        dbus_error_free(&error);
        return primary;
    }

    bool releaseService() {
        DBusError error;
        dbus_error_init(&error);
        const int reply = dbus_bus_release_name(
            connection_, "org.freedesktop.Notifications", &error);
        const bool released = reply == DBUS_RELEASE_NAME_REPLY_RELEASED;
        dbus_error_free(&error);
        return released;
    }

    void pump() {
        if (connection_ == nullptr) return;
        dbus_connection_read_write(connection_, 0);
        while (dbus_connection_dispatch(connection_) ==
               DBUS_DISPATCH_DATA_REMAINS) {
        }
    }

    bool waitForNotify(int count) {
        for (int i = 0; i < 1000; ++i) {
            pump();
            if (notifyCount_ >= count) return true;
            usleep(1000);
        }
        return false;
    }

    const NotifyCall& last() const { return last_; }

private:
    static DBusHandlerResult messageThunk(DBusConnection* connection,
                                           DBusMessage* message, void* data) {
        return static_cast<FakeNotifications*>(data)->handleMessage(
            connection, message);
    }

    DBusHandlerResult handleMessage(DBusConnection* connection,
                                    DBusMessage* message) {
        if (!dbus_message_is_method_call(message,
                                         "org.freedesktop.Notifications",
                                         "Notify")) {
            return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
        }
        NotifyCall call;
        call.received = true;
        const char* signature = dbus_message_get_signature(message);
        call.signature = signature != nullptr ? signature : "";

        DBusMessageIter args;
        bool ok = dbus_message_iter_init(message, &args);
        auto readString = [&args](std::string& field) {
            auto value = readStringArg(&args);
            if (!value) return false;
            field = std::move(*value);
            return true;
        };
        if (ok && !readString(call.appName)) ok = false;
        if (ok && (!dbus_message_iter_next(&args) ||
                   dbus_message_iter_get_arg_type(&args) !=
                       DBUS_TYPE_UINT32)) {
            ok = false;
        }
        if (ok) {
            dbus_uint32_t replacesId = 0;
            dbus_message_iter_get_basic(&args, &replacesId);
            (void)replacesId;
        }
        if (ok && (!dbus_message_iter_next(&args) ||
                   !readString(call.appIcon))) {
            ok = false;
        }
        if (ok && (!dbus_message_iter_next(&args) ||
                   !readString(call.summary))) {
            ok = false;
        }
        if (ok && (!dbus_message_iter_next(&args) ||
                   !readString(call.body))) {
            ok = false;
        }
        if (ok && (!dbus_message_iter_next(&args) ||
                   dbus_message_iter_get_arg_type(&args) !=
                       DBUS_TYPE_ARRAY)) {
            ok = false;
        }
        if (ok) {
            DBusMessageIter actions;
            dbus_message_iter_recurse(&args, &actions);
            while (dbus_message_iter_get_arg_type(&actions) ==
                   DBUS_TYPE_STRING) {
                ++call.actionsCount;
                if (!dbus_message_iter_next(&actions)) break;
            }
        }
        if (ok && (!dbus_message_iter_next(&args) ||
                   dbus_message_iter_get_arg_type(&args) !=
                       DBUS_TYPE_ARRAY)) {
            ok = false;
        }
        if (ok) {
            DBusMessageIter hints;
            dbus_message_iter_recurse(&args, &hints);
            while (dbus_message_iter_get_arg_type(&hints) ==
                   DBUS_TYPE_DICT_ENTRY) {
                ++call.hintsCount;
                DBusMessageIter entry;
                dbus_message_iter_recurse(&hints, &entry);
                const char* key = nullptr;
                if (dbus_message_iter_get_arg_type(&entry) ==
                    DBUS_TYPE_STRING) {
                    dbus_message_iter_get_basic(&entry, &key);
                }
                if (key != nullptr && dbus_message_iter_next(&entry) &&
                    dbus_message_iter_get_arg_type(&entry) ==
                        DBUS_TYPE_VARIANT) {
                    DBusMessageIter variant;
                    dbus_message_iter_recurse(&entry, &variant);
                    const int valueType =
                        dbus_message_iter_get_arg_type(&variant);
                    if (std::strcmp(key, "desktop-entry") == 0) {
                        call.desktopEntryType = valueType;
                        if (valueType == DBUS_TYPE_STRING) {
                            const char* value = nullptr;
                            dbus_message_iter_get_basic(&variant, &value);
                            call.desktopEntry = value != nullptr ? value : "";
                        }
                    }
                }
                if (!dbus_message_iter_next(&hints)) break;
            }
        }
        if (ok && (!dbus_message_iter_next(&args) ||
                   dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_INT32)) {
            ok = false;
        }
        if (ok) dbus_message_iter_get_basic(&args, &call.expireTimeout);
        if (!ok) call.signature += ":malformed";

        last_ = call;
        ++notifyCount_;

        DBusMessage* reply = dbus_message_new_method_return(message);
        if (reply != nullptr) {
            dbus_connection_send(connection, reply, nullptr);
            dbus_connection_flush(connection);
            dbus_message_unref(reply);
        }
        return DBUS_HANDLER_RESULT_HANDLED;
    }

    bool startDaemon() {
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
                   "--print-address=1", "--print-pid=1",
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
        address_ = output.substr(0, newline);
        daemonPid_ = static_cast<pid_t>(
            std::strtol(output.substr(newline + 1, second - newline - 1).c_str(),
                        nullptr, 10));
        return !address_.empty() && daemonPid_ > 0;
    }

    std::string address_;
    pid_t daemonPid_ = -1;
    DBusConnection* connection_ = nullptr;
    DBusObjectPathVTable vtable_{};
    NotifyCall last_;
    int notifyCount_ = 0;
};

}  // namespace

int main() {
    FakeNotifications fake;
    if (!fake.start()) {
        std::printf(
            "skipped: cannot start a private dbus-daemon for notification "
            "tests\n");
        return 77;
    }

    // The bus is reachable but no notification daemon owns the service: the
    // backend reports false so the app falls back to flashing the window.
    CHECK(!sendLinuxNotification("No daemon", "discarded"));

    CHECK(fake.ownService());
    CHECK(sendLinuxNotification("Build finished", "exit 0"));
    CHECK(fake.waitForNotify(1));
    const NotifyCall first = fake.last();
    CHECK(first.received);
    CHECK(first.signature == "susssasa{sv}i");
    CHECK(first.appName == kAppName);
    CHECK(first.appName == "popterm");
    CHECK(first.appIcon == kAppIconName);
    CHECK(first.appIcon == "popterm");
    CHECK(first.summary == "Build finished");
    CHECK(first.body == "exit 0");
    CHECK(first.actionsCount == 0);
    CHECK(first.hintsCount == 1);
    CHECK(first.desktopEntryType == DBUS_TYPE_STRING);
    CHECK(first.desktopEntry == kAppId);
    CHECK(first.desktopEntry == "popterm");
    CHECK(first.expireTimeout == -1);

    // OSC 9 has no title: the summary falls back to the application name.
    CHECK(sendLinuxNotification("", "only body"));
    CHECK(fake.waitForNotify(2));
    const NotifyCall second = fake.last();
    CHECK(second.received);
    CHECK(second.appName == kAppName);
    CHECK(second.appIcon == kAppIconName);
    CHECK(second.summary == kAppName);
    CHECK(second.body == "only body");
    CHECK(second.desktopEntry == kAppId);

    // Losing the daemon restores the flashing fallback.
    CHECK(fake.releaseService());
    CHECK(!sendLinuxNotification("After daemon exit", "discarded"));

    if (gFailures != 0) {
        std::fprintf(stderr, "%d notification check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("all tests passed\n");
    return EXIT_SUCCESS;
}
