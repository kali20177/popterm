#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/UniqueFd.h"

namespace pt {

// Outcome of a protocol-gated command send.
//   Sent         the daemon accepted the command
//   NoInstance   nobody was listening; nothing was sent
//   Incompatible a daemon answered, but its hello is missing or names a
//                different protocol; the command was deliberately not sent
//   Failed       the hello matched but sending the command (or its "ok") failed
enum class SendOutcome { Sent, NoInstance, Incompatible, Failed };

// What `--import-theme` should do after patching a config file.
//   Reload         the resident is compatible and either loaded the patched
//                  file or did not advertise one; send `reload`
//   NoInstance     nobody is listening
//   Incompatible   the hello is missing, legacy "ok", or another protocol;
//                  never send the command
//   ConfigMismatch compatible, but the resident loaded a different config
//                  file, so `reload` would re-read the wrong file
enum class ImportReload { Reload, NoInstance, Incompatible, ConfigMismatch };

struct ImportReloadDecision {
    ImportReload action = ImportReload::NoInstance;
    // Daemon's reported hello fields; empty/0 when it did not answer.
    std::string version;
    int protocol = 0;
    // Empty when the daemon did not advertise a config file (older protocol).
    std::string daemonConfigPath;
};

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
    // Version 3 adds an optional activation token after a tab on commands
    // that can show a window.
    static constexpr int kProtocolVersion = 3;

    // Reads a usable Wayland activation token from XDG_ACTIVATION_TOKEN.
    // Returns an empty string when the variable is unset, empty or malformed.
    // Callers must never log the token or persist it.
    static std::string activationTokenFromEnvironment();

    // Same validation as activationTokenFromEnvironment(), and removes
    // XDG_ACTIVATION_TOKEN from the environment whether it was valid or not.
    // Cold starts use this before SDL_ShowWindow so SDL's Wayland backend
    // cannot consume and misapply the token to the first window it maps.
    static std::string takeActivationTokenFromEnvironment();

    // The full hello reply: "popterm <version> protocol <n>", followed by
    // " config <path>" when the daemon advertises the config file it loaded.
    // The path is the rest of the line and is intentionally not tokenised, so
    // it may contain spaces; it must not contain a newline.
    static std::string helloResponse(const std::string& configPath = {});

    // Connects, sends one line, waits briefly for "ok" and returns true if the
    // running instance accepted the command. A non-empty activationToken is
    // encoded after a tab; an empty token is not written to the socket.
    static bool sendCommand(const std::string& path, std::string_view command,
                            std::string_view activationToken = {});

    // Asks a running instance for its hello line. Returns false when nobody is
    // listening, the reply times out, or an older daemon answers "ok" instead
    // of naming a protocol version. `configPath`, when non-null, receives the
    // optional ` config ` suffix and is empty when the daemon did not report
    // one (protocol 1 daemons never do).
    static bool queryProtocol(const std::string& path, std::string* version,
                              int* protocol,
                              std::string* configPath = nullptr);

    // Single implementation of the "do not push new commands into an old
    // daemon" policy: probe, ask `hello`, and only send when the reported
    // protocol is kProtocolVersion. On Incompatible (and on Sent) `version`,
    // `protocol` and `configPath` receive the daemon's report; a legacy daemon
    // that only answers "ok" leaves them empty/0.
    static SendOutcome sendCompatibleCommand(
        const std::string& path, std::string_view command,
        std::string* version = nullptr, int* protocol = nullptr,
        std::string* configPath = nullptr,
        std::string_view activationToken = {});

    // Read-only pre-flight for `--import-theme`: asks the resident which config
    // file it loaded and decides whether `reload` would re-read the file that
    // was just patched. Never sends a command.
    static ImportReloadDecision importReloadDecision(
        const std::string& path, const std::string& patchedConfigPath);

    // Compares two config file paths after canonicalisation: relative
    // spellings, "." / ".." segments and (when the file exists) symlinks are
    // resolved, so `a`, `./a` and the absolute form of the same file match.
    static bool configPathsMatch(const std::string& a, const std::string& b);

    // True when a process is listening on `path`.
    static bool probe(const std::string& path);

    // Config file this daemon actually loaded. Advertised in every hello reply
    // so a client can tell whether `reload` would re-read the file it patched.
    // Set it after the config is loaded and before listen() serves a hello.
    void setConfigPath(std::string path);

    // Creates the listening socket. Refuses to take over from a live instance;
    // only a stale socket left by a crashed process is unlinked.
    bool listen(const std::string& path, std::string* err);
    int fd() const;
    void close();

    // Descriptor readiness the event loop should watch so a connecting or
    // talking client wakes it immediately. The listener and live client
    // sockets are included; read is set for input/accept, write when a
    // response is still queued.
    struct PollFd {
        int fd = -1;
        bool read = false;
        bool write = false;
    };

    // Services accepts, reads, writes and idle timeouts without blocking. The
    // callback runs for each real command in arrival order; hello is answered
    // inside this call. A client that connects without sending data occupies
    // only a bounded client slot and is closed after the idle timeout, so it
    // never stalls the main loop or other clients.
    void poll(const std::function<void(std::string_view command,
                                       std::string_view activationToken)>& cb);

    // Fds to watch while the main loop sleeps. Safe to call when not
    // listening (returns nothing).
    void pollFds(std::vector<PollFd>* out) const;

    // Milliseconds until poll() has time-driven work (closing a stalled
    // client), or nullopt when no client has a deadline.
    std::optional<int64_t> nextTimeoutMs() const;

private:
    struct Client;
    std::vector<Client> clients_;
    UniqueFd fd_;
    std::string path_;
    std::string configPath_;
};

}  // namespace pt
