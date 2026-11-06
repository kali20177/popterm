#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace pt {

// Unix-socket single-instance channel. The listener runs on the main thread;
// poll() is called from the event loop.
class SingleInstance {
public:
    SingleInstance();
    ~SingleInstance();

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;

    // Default socket path:
    //   Linux: $XDG_RUNTIME_DIR/popterm-$UID.sock
    //   macOS: $TMPDIR/popterm-$UID.sock
    static std::string defaultPath();

    // Wire protocol version spoken over the socket. Bump it whenever a new
    // command or reply could be misread by an older daemon.
    static constexpr int kProtocolVersion = 1;

    // The full hello reply: "popterm <version> protocol <n>".
    static std::string helloResponse();

    // Connects, sends one line, waits briefly for "ok" and returns true if the
    // running instance accepted the command.
    static bool sendCommand(const std::string& path, std::string_view command);

    // Asks a running instance for its hello line. Returns false when nobody is
    // listening, the reply times out, or an older daemon answers "ok" instead
    // of naming a protocol version.
    static bool queryProtocol(const std::string& path, std::string* version,
                              int* protocol);

    // True when a process is listening on `path`.
    static bool probe(const std::string& path);

    // Creates the listening socket. Refuses to take over from a live instance;
    // only a stale socket left by a crashed process is unlinked.
    bool listen(const std::string& path, std::string* err);
    int fd() const;
    void close();

    // Reads one or more pending commands and invokes cb for each.
    void poll(const std::function<void(std::string_view)>& cb);

private:
    int fd_ = -1;
    std::string path_;
};

}  // namespace pt
