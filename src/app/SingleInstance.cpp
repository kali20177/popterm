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
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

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

// Connects a client socket to `path`. Returns an invalid UniqueFd when the
// connection fails; "nobody listening" is an ordinary answer, so it is not
// logged as an error.
UniqueFd connectClient(const std::string& path) {
    sockaddr_un addr{};
    std::string err;
    if (!fillAddress(path, &addr, &err)) {
        logWarn("ipc: {}", err.c_str());
        return UniqueFd{};
    }

    UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
    if (!fd) {
        logWarn("ipc: socket(): {}", std::strerror(errno));
        return UniqueFd{};
    }
    (void)setCloexec(fd.get());
    suppressSigPipe(fd.get());

    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&addr),
                  sizeof(addr)) != 0) {
        const int e = errno;
        // Nobody listening: normal "not running" answer.
        if (e != ECONNREFUSED && e != ENOENT && e != ENOTSOCK) {
            logWarn("ipc: connect({}): {}", path.c_str(), std::strerror(e));
        }
        return UniqueFd{};
    }
    return fd;
}

void setRecvTimeout(int fd, long microseconds) {
    timeval timeout{};
    timeout.tv_sec = microseconds / 1000000;
    timeout.tv_usec = microseconds % 1000000;
    if (::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) !=
        0) {
        logWarn("ipc: SO_RCVTIMEO: {}", std::strerror(errno));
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

constexpr size_t kMaxActivationTokenBytes = 4096;
constexpr size_t kMaxCommandLineBytes = 16384;
constexpr char kActivationSeparator = '\t';

bool usableActivationToken(std::string_view token) {
    if (token.empty() || token.size() > kMaxActivationTokenBytes) return false;
    for (char c : token) {
        const unsigned char ch = static_cast<unsigned char>(c);
        if (ch < 0x20 || ch == 0x7f) return false;
    }
    return true;
}

void appendHex(std::string* out, std::string_view bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (char c : bytes) {
        const unsigned char ch = static_cast<unsigned char>(c);
        out->push_back(kHex[ch >> 4]);
        out->push_back(kHex[ch & 0x0f]);
    }
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool decodeHex(std::string_view encoded, std::string* out) {
    if (encoded.empty() || encoded.size() % 2 != 0 ||
        encoded.size() > kMaxActivationTokenBytes * 2) {
        return false;
    }
    out->clear();
    out->reserve(encoded.size() / 2);
    for (size_t i = 0; i < encoded.size(); i += 2) {
        const int hi = hexValue(encoded[i]);
        const int lo = hexValue(encoded[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out->push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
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

std::string SingleInstance::activationTokenFromEnvironment() {
    const char* token = std::getenv("XDG_ACTIVATION_TOKEN");
    if (token == nullptr) return {};
    std::string value(token);
    if (!usableActivationToken(value)) return {};
    return value;
}

std::string SingleInstance::takeActivationTokenFromEnvironment() {
    std::string token = activationTokenFromEnvironment();
    ::unsetenv("XDG_ACTIVATION_TOKEN");
    return token;
}

std::string SingleInstance::helloResponse(const std::string& configPath) {
    std::string reply = std::string("popterm ") + POPTERM_VERSION +
                        " protocol " + std::to_string(kProtocolVersion);
    if (!configPath.empty()) {
        // Everything after " config " is the path; clients must not tokenise
        // it, because a POSIX path may contain spaces.
        reply += " config ";
        reply += configPath;
    }
    return reply;
}

bool SingleInstance::sendCommand(const std::string& path,
                                 std::string_view command,
                                 std::string_view activationToken) {
    UniqueFd fd = connectClient(path);
    if (!fd) return false;

    std::string line(command);
    if (usableActivationToken(activationToken)) {
        line.push_back(kActivationSeparator);
        appendHex(&line, activationToken);
    }
    line.push_back('\n');
    if (!sendAll(fd.get(), line)) return false;

    setRecvTimeout(fd.get(), 500 * 1000);  // 500 ms

    char reply[16];
    const ssize_t n = ::recv(fd.get(), reply, sizeof(reply), 0);
    if (n <= 0) return false;
    return std::string_view(reply, static_cast<size_t>(n)).starts_with("ok");
}

bool SingleInstance::queryProtocol(const std::string& path, std::string* version,
                                   int* protocol, std::string* configPath) {
    if (version) version->clear();
    if (protocol) *protocol = 0;
    if (configPath) configPath->clear();

    UniqueFd fd = connectClient(path);
    if (!fd) return false;

    if (!sendAll(fd.get(), "hello\n")) return false;

    // A healthy daemon answers immediately; the short timeout keeps a hung or
    // pre-handshake server from stalling every CLI invocation.
    setRecvTimeout(fd.get(), 500 * 1000);  // 500 ms
    std::string line;
    // The protocol 2 trailer carries a filesystem path, so allow the platform
    // maximum instead of the tiny command-line size.
    const bool gotLine = readLine(fd.get(), 4096, &line);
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

    // Optional trailer from protocol 2 onwards: " config <path>". The path is
    // the rest of the line, so it is read raw instead of as one more token.
    // Unknown trailers are ignored; a daemon that predates them simply leaves
    // configPath empty.
    if (configPath) {
        std::string configTag;
        if (in >> configTag; configTag == "config") {
            std::string daemonConfig;
            std::getline(in, daemonConfig);
            if (!daemonConfig.empty() && daemonConfig.front() == ' ') {
                daemonConfig.erase(0, 1);
            }
            *configPath = std::move(daemonConfig);
        }
    }
    return true;
}

SendOutcome SingleInstance::sendCompatibleCommand(
    const std::string& path, std::string_view command, std::string* version,
    int* protocol, std::string* configPath, std::string_view activationToken) {
    if (version) version->clear();
    if (protocol) *protocol = 0;
    if (configPath) configPath->clear();

    // Nobody listening: an ordinary "not running" answer, never a send.
    if (!probe(path)) return SendOutcome::NoInstance;

    std::string reportedVersion;
    int reportedProtocol = 0;
    std::string reportedConfigPath;
    if (!queryProtocol(path, &reportedVersion, &reportedProtocol,
                       &reportedConfigPath)) {
        // A legacy daemon answers "ok" to every line instead of naming a
        // protocol; treat that as incompatible rather than delivering blindly.
        return SendOutcome::Incompatible;
    }

    if (version) *version = reportedVersion;
    if (protocol) *protocol = reportedProtocol;
    if (configPath) *configPath = reportedConfigPath;
    if (reportedProtocol != kProtocolVersion) return SendOutcome::Incompatible;

    return sendCommand(path, command, activationToken) ? SendOutcome::Sent
                                                       : SendOutcome::Failed;
}

namespace {

// Canonical form for comparing config file paths. absolute() runs first
// because libstdc++'s weakly_canonical() returns a *relative* path when no
// component exists yet ("a" stays "a" while "./a" becomes /cwd/a); with the
// absolute form both sides resolve the existing prefix and normalise the rest
// lexically, so a config file that does not exist yet still compares equal.
std::filesystem::path normalizedConfigPath(const std::string& path) {
    std::error_code ec;
    std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    if (ec) {
        ec.clear();
        absolute = std::filesystem::path(path);
    }
    std::filesystem::path normalized =
        std::filesystem::weakly_canonical(absolute, ec);
    if (ec) {
        ec.clear();
        normalized = absolute.lexically_normal();
    }
    return normalized;
}

}  // namespace

bool SingleInstance::configPathsMatch(const std::string& a,
                                      const std::string& b) {
    if (a.empty() || b.empty()) return a.empty() && b.empty();
    return normalizedConfigPath(a) == normalizedConfigPath(b);
}

ImportReloadDecision SingleInstance::importReloadDecision(
    const std::string& path, const std::string& patchedConfigPath) {
    ImportReloadDecision decision;
    if (!probe(path)) return decision;  // NoInstance

    std::string version;
    int protocol = 0;
    std::string daemonConfigPath;
    if (!queryProtocol(path, &version, &protocol, &daemonConfigPath)) {
        decision.action = ImportReload::Incompatible;
        return decision;
    }

    decision.version = std::move(version);
    decision.protocol = protocol;
    decision.daemonConfigPath = std::move(daemonConfigPath);
    if (decision.protocol != kProtocolVersion) {
        decision.action = ImportReload::Incompatible;
        return decision;
    }

    // Protocol 2 daemons advertise the file they loaded. When it is a
    // different file, `reload` would re-read that file and silently discard
    // this import, so the caller must not send it.
    if (!decision.daemonConfigPath.empty() &&
        !configPathsMatch(patchedConfigPath, decision.daemonConfigPath)) {
        decision.action = ImportReload::ConfigMismatch;
        return decision;
    }

    decision.action = ImportReload::Reload;
    return decision;
}

bool SingleInstance::probe(const std::string& path) {
    sockaddr_un addr{};
    if (!fillAddress(path, &addr, nullptr)) return false;

    UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
    if (!fd) return false;
    (void)setCloexec(fd.get());
    suppressSigPipe(fd.get());

    return ::connect(fd.get(), reinterpret_cast<const sockaddr*>(&addr),
                     sizeof(addr)) == 0;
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

    UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM, 0));
    if (!fd) {
        if (err) *err = std::string("socket(): ") + std::strerror(errno);
        return false;
    }
    // Set before bind/listen so a failed later step cannot leak the socket.
    (void)setCloexec(fd.get());
    suppressSigPipe(fd.get());

    if (::bind(fd.get(), reinterpret_cast<const sockaddr*>(&addr),
               sizeof(addr)) != 0) {
        if (err) {
            *err = "bind(" + path + "): " + std::strerror(errno);
        }
        return false;
    }

    if (::listen(fd.get(), 8) != 0) {
        if (err) *err = std::string("listen(): ") + std::strerror(errno);
        return false;
    }

    const int flags = ::fcntl(fd.get(), F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd.get(), F_SETFL, flags | O_NONBLOCK) != 0) {
        if (err) {
            *err = std::string("fcntl(O_NONBLOCK): ") + std::strerror(errno);
        }
        return false;
    }

    fd_ = std::move(fd);
    path_ = path;
    logInfo("ipc: listening on {}", path_.c_str());
    return true;
}

void SingleInstance::setConfigPath(std::string path) {
    configPath_ = std::move(path);
}

int SingleInstance::fd() const { return fd_.get(); }

void SingleInstance::close() {
    logDebug("ipc: closing socket");
    fd_.reset();
    if (!path_.empty()) {
        ::unlink(path_.c_str());
        path_.clear();
    }
}

void SingleInstance::poll(
    const std::function<void(std::string_view, std::string_view)>& cb) {
    if (!fd_) return;

    for (;;) {
        sockaddr_storage peer{};
        socklen_t peerLen = sizeof(peer);
        UniqueFd client(::accept(fd_.get(),
                                 reinterpret_cast<sockaddr*>(&peer), &peerLen));
        if (!client) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK &&
                errno != ECONNABORTED) {
                logWarn("ipc: accept(): {}", std::strerror(errno));
            }
            return;
        }

        suppressSigPipe(client.get());
        (void)setCloexec(client.get());
        // On macOS/BSD an accepted socket inherits O_NONBLOCK from the
        // non-blocking listener. The SO_RCVTIMEO below then has no effect and
        // a client that connects just before sending its line (a hello, for
        // example) is misread as an empty command. Blocking recv() makes the
        // timeout the one bounded wait this loop promises.
        const int clientFlags = ::fcntl(client.get(), F_GETFL, 0);
        if (clientFlags >= 0) {
            (void)::fcntl(client.get(), F_SETFL, clientFlags & ~O_NONBLOCK);
        }
        timeval timeout{};
        timeout.tv_sec = 0;
        timeout.tv_usec = 100 * 1000;
        (void)::setsockopt(client.get(), SOL_SOCKET, SO_RCVTIMEO, &timeout,
                           sizeof(timeout));

        // Command lines are short, but an activation token is hex encoded
        // after a tab. Read until newline or the bounded line cap; a partial
        // line without a newline is still accepted as a command.
        std::string data;
        char buffer[4096];
        for (;;) {
            const ssize_t n = ::recv(client.get(), buffer, sizeof(buffer), 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            data.append(buffer, static_cast<size_t>(n));
            if (data.find('\n') != std::string::npos) break;
            if (data.size() >= kMaxCommandLineBytes) break;
        }
        bool sawCommand = false;
        if (!data.empty()) {
            std::string_view dataView(data);
            size_t start = 0;
            while (start < dataView.size()) {
                const size_t newline = dataView.find('\n', start);
                std::string_view line =
                    newline == std::string_view::npos
                        ? dataView.substr(start)
                        : dataView.substr(start, newline - start);
                if (!line.empty() && line.back() == '\r') {
                    line.remove_suffix(1);
                }
                if (!line.empty()) {
                    std::string_view command = line;
                    std::string activationToken;
                    bool malformed = false;
                    const size_t tab = line.find(kActivationSeparator);
                    if (tab != std::string_view::npos) {
                        command = line.substr(0, tab);
                        const std::string_view encoded = line.substr(tab + 1);
                        if (command.empty() || !decodeHex(encoded, &activationToken) ||
                            !usableActivationToken(activationToken)) {
                            malformed = true;
                        }
                    }
                    if (command == "hello" && !activationToken.empty()) {
                        malformed = true;
                    }
                    if (malformed) {
                        logWarn("ipc: rejected malformed command line");
                    } else if (command == "hello") {
                        // Read-only handshake: it must never reach the app, so
                        // a probing client cannot trigger a command.
                        const std::string reply =
                            helloResponse(configPath_) + "\n";
                        (void)sendAll(client.get(), reply);
                        logDebug("ipc: hello handshake served");
                    } else {
                        if (cb) cb(command, activationToken);
                        sawCommand = true;
                    }
                }
                if (newline == std::string_view::npos) break;
                start = newline + 1;
            }
        }

        // Only a real command gets the legacy acknowledgement. A pure
        // handshake gets only its hello line, and a client that connects and
        // sends nothing (recv timeout) must not receive a false "ok": that
        // would look like a command was accepted and run.
        if (sawCommand) (void)sendAll(client.get(), "ok\n");
    }
}

}  // namespace pt
