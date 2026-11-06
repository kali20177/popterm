#include "app/SingleInstance.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <string_view>

#include "core/Log.h"

// Test targets link this file without the executable's compile definition; the
// handshake still has to work there, so fall back to a neutral version.
#ifndef POPTERM_VERSION
#define POPTERM_VERSION "unknown"
#endif

namespace pt {
namespace {

std::string joinDir(std::string dir) {
    if (dir.empty() || dir.back() != '/') dir.push_back('/');
    return dir;
}

bool fillAddress(const std::string& path, sockaddr_un* addr, std::string* err) {
    if (path.empty()) {
        if (err) *err = "empty socket path";
        return false;
    }
    if (path.size() >= sizeof(addr->sun_path)) {
        if (err) *err = "socket path too long: " + path;
        return false;
    }
    std::memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    std::memcpy(addr->sun_path, path.c_str(), path.size() + 1);
    return true;
}

// A listening socket must never leak into a spawned shell: the shell would
// keep the IPC channel alive after popterm exits and could hold the path open.
bool setCloexec(int fd) {
    const int flags = ::fcntl(fd, F_GETFD, 0);
    return flags >= 0 && ::fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

// Writing to a closed peer raises SIGPIPE by default. The signal would kill the
// whole terminal, so suppress it per socket where the platform requires it.
void suppressSigPipe(int fd) {
#ifdef SO_NOSIGPIPE
    const int one = 1;
    (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
    (void)fd;
#endif
}

bool sendAll(int fd, std::string_view data) {
    size_t offset = 0;
    while (offset < data.size()) {
#ifdef MSG_NOSIGNAL
        const ssize_t n = ::send(fd, data.data() + offset,
                                 data.size() - offset, MSG_NOSIGNAL);
#else
        const ssize_t n =
            ::send(fd, data.data() + offset, data.size() - offset, 0);
#endif
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        offset += static_cast<size_t>(n);
    }
    return true;
}

// Connects a client socket to `path`. Returns -1 when the connection fails;
// "nobody listening" is an ordinary answer, so it is not logged as an error.
int connectClient(const std::string& path) {
    sockaddr_un addr{};
    std::string err;
    if (!fillAddress(path, &addr, &err)) {
        logWarn("ipc: %s", err.c_str());
        return -1;
    }

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        logWarn("ipc: socket(): %s", std::strerror(errno));
        return -1;
    }
    (void)setCloexec(fd);
    suppressSigPipe(fd);

    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) !=
        0) {
        const int e = errno;
        ::close(fd);
        // Nobody listening: normal "not running" answer.
        if (e != ECONNREFUSED && e != ENOENT && e != ENOTSOCK) {
            logWarn("ipc: connect(%s): %s", path.c_str(), std::strerror(e));
        }
        return -1;
    }
    return fd;
}

void setRecvTimeout(int fd, long microseconds) {
    timeval timeout{};
    timeout.tv_sec = microseconds / 1000000;
    timeout.tv_usec = microseconds % 1000000;
    if (::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) !=
        0) {
        logWarn("ipc: SO_RCVTIMEO: %s", std::strerror(errno));
    }
}

// Reads one newline-terminated line (or whatever arrived before EOF) within the
// socket's receive timeout. Returns false on timeout or error.
bool readLine(int fd, size_t maxLine, std::string* out) {
    out->clear();
    char buffer[128];
    for (;;) {
        if (out->size() > maxLine) return false;
        const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) {
            if (out->empty()) return false;
            if (out->back() == '\r') out->pop_back();
            return true;
        }
        out->append(buffer, static_cast<size_t>(n));
        const size_t newline = out->find('\n');
        if (newline != std::string::npos) {
            out->resize(newline);
            if (!out->empty() && out->back() == '\r') out->pop_back();
            return true;
        }
    }
}

}  // namespace

SingleInstance::SingleInstance() = default;

SingleInstance::~SingleInstance() { close(); }

std::string SingleInstance::defaultPath() {
#ifdef __APPLE__
    const char* dir = std::getenv("TMPDIR");
    const std::string base =
        (dir && *dir) ? joinDir(dir) : std::string("/tmp/");
#else
    const char* dir = std::getenv("XDG_RUNTIME_DIR");
    const std::string base =
        (dir && *dir) ? joinDir(dir) : std::string("/tmp/");
#endif
    const std::string uid =
        std::to_string(static_cast<long long>(::getuid()));
    return base + "popterm-" + uid + ".sock";
}

std::string SingleInstance::helloResponse() {
    return std::string("popterm ") + POPTERM_VERSION + " protocol " +
           std::to_string(kProtocolVersion);
}

bool SingleInstance::sendCommand(const std::string& path,
                                 std::string_view command) {
    const int fd = connectClient(path);
    if (fd < 0) return false;

    std::string line(command);
    line.push_back('\n');
    if (!sendAll(fd, line)) {
        ::close(fd);
        return false;
    }

    setRecvTimeout(fd, 500 * 1000);  // 500 ms

    char reply[16];
    const ssize_t n = ::recv(fd, reply, sizeof(reply), 0);
    ::close(fd);
    if (n <= 0) return false;
    return std::string_view(reply, static_cast<size_t>(n)).starts_with("ok");
}

bool SingleInstance::queryProtocol(const std::string& path, std::string* version,
                                   int* protocol) {
    if (version) version->clear();
    if (protocol) *protocol = 0;

    const int fd = connectClient(path);
    if (fd < 0) return false;

    if (!sendAll(fd, "hello\n")) {
        ::close(fd);
        return false;
    }

    // A healthy daemon answers immediately; the short timeout keeps a hung or
    // pre-handshake server from stalling every CLI invocation.
    setRecvTimeout(fd, 500 * 1000);  // 500 ms
    std::string line;
    const bool gotLine = readLine(fd, 256, &line);
    ::close(fd);
    if (!gotLine) return false;

    // "popterm <version> protocol <n>". An old daemon answered "ok" to every
    // command, which has no version or protocol field and is rejected here.
    std::istringstream in(line);
    std::string tag;
    std::string reportedVersion;
    std::string protocolTag;
    int reportedProtocol = 0;
    if (!(in >> tag >> reportedVersion >> protocolTag >> reportedProtocol)) {
        return false;
    }
    if (tag != "popterm" || protocolTag != "protocol" ||
        reportedProtocol <= 0) {
        return false;
    }

    if (version) *version = reportedVersion;
    if (protocol) *protocol = reportedProtocol;
    return true;
}

bool SingleInstance::probe(const std::string& path) {
    sockaddr_un addr{};
    if (!fillAddress(path, &addr, nullptr)) return false;

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    (void)setCloexec(fd);
    suppressSigPipe(fd);

    const bool alive =
        ::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) ==
        0;
    ::close(fd);
    return alive;
}

bool SingleInstance::listen(const std::string& path, std::string* err) {
    close();

    sockaddr_un addr{};
    if (!fillAddress(path, &addr, err)) return false;

    // Never steal a live socket: unlinking it would leave the running instance
    // unreachable (its window still on screen, `popterm --quit` aimed at the
    // newcomer). Only a stale socket from a crashed process is replaced.
    if (probe(path)) {
        if (err) *err = "another instance is already running";
        return false;
    }
    ::unlink(path.c_str());

    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        if (err) *err = std::string("socket(): ") + std::strerror(errno);
        return false;
    }
    // Set before bind/listen so a failed later step cannot leak the socket.
    (void)setCloexec(fd);
    suppressSigPipe(fd);

    if (::bind(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) !=
        0) {
        if (err) {
            *err = "bind(" + path + "): " + std::strerror(errno);
        }
        ::close(fd);
        return false;
    }

    if (::listen(fd, 8) != 0) {
        if (err) *err = std::string("listen(): ") + std::strerror(errno);
        ::close(fd);
        return false;
    }

    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        if (err) {
            *err = std::string("fcntl(O_NONBLOCK): ") + std::strerror(errno);
        }
        ::close(fd);
        return false;
    }

    fd_ = fd;
    path_ = path;
    logInfo("ipc: listening on %s", path_.c_str());
    return true;
}

int SingleInstance::fd() const { return fd_; }

void SingleInstance::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    if (!path_.empty()) {
        ::unlink(path_.c_str());
        path_.clear();
    }
}

void SingleInstance::poll(const std::function<void(std::string_view)>& cb) {
    if (fd_ < 0) return;

    for (;;) {
        sockaddr_storage peer{};
        socklen_t peerLen = sizeof(peer);
        const int client = ::accept(fd_, reinterpret_cast<sockaddr*>(&peer),
                                    &peerLen);
        if (client < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK &&
                errno != ECONNABORTED) {
                logWarn("ipc: accept(): %s", std::strerror(errno));
            }
            return;
        }

        suppressSigPipe(client);
        (void)setCloexec(client);
        timeval timeout{};
        timeout.tv_sec = 0;
        timeout.tv_usec = 100 * 1000;
        (void)::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                           sizeof(timeout));

        // Commands are a few bytes; one read is enough. A partial line is still
        // accepted as a command (clients send one short line).
        char buffer[256];
        const ssize_t n = ::recv(client, buffer, sizeof(buffer), 0);
        bool sawHello = false;
        bool sawCommand = false;
        if (n > 0) {
            std::string_view data(buffer, static_cast<size_t>(n));
            size_t start = 0;
            while (start < data.size()) {
                const size_t newline = data.find('\n', start);
                std::string_view line =
                    newline == std::string_view::npos
                        ? data.substr(start)
                        : data.substr(start, newline - start);
                if (!line.empty() && line.back() == '\r') {
                    line.remove_suffix(1);
                }
                if (!line.empty()) {
                    if (line == "hello") {
                        // Read-only handshake: it must never reach the app, so
                        // a probing client cannot trigger a command.
                        const std::string reply = helloResponse() + "\n";
                        (void)sendAll(client, reply);
                        sawHello = true;
                    } else {
                        if (cb) cb(line);
                        sawCommand = true;
                    }
                }
                if (newline == std::string_view::npos) break;
                start = newline + 1;
            }
        }

        // Ordinary commands keep the legacy acknowledgement; a pure handshake
        // gets only its hello line.
        if (sawCommand || !sawHello) (void)sendAll(client, "ok\n");
        ::close(client);
    }
}

}  // namespace pt
