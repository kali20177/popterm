#include "app/SingleInstance.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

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

bool sendAllTracked(int fd, std::string_view data, size_t* sent) {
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
            if (sent) *sent = offset;
            return false;
        }
        if (n == 0) {
            if (sent) *sent = offset;
            return false;
        }
        offset += static_cast<size_t>(n);
    }
    if (sent) *sent = offset;
    return true;
}

bool sendAll(int fd, std::string_view data) {
    return sendAllTracked(fd, data, nullptr);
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

enum class AckRead { Ok, Closed, Failed };

// Waits for the complete acknowledgement line. A connection that closes
// without sending any byte is reported separately so only that case can take
// the old-daemon fallback; a partial line or a timeout must not retry a
// command that may already have been executed.
AckRead readAck(int fd) {
    std::string line;
    for (;;) {
        char buffer[16];
        const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (line.empty() &&
                (errno == ECONNRESET || errno == EPIPE)) {
                return AckRead::Closed;
            }
            return AckRead::Failed;
        }
        if (n == 0) {
            return line.empty() ? AckRead::Closed : AckRead::Failed;
        }
        line.append(buffer, static_cast<size_t>(n));
        const size_t newline = line.find('\n');
        if (newline != std::string::npos) {
            line.resize(newline);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return line == "ok" ? AckRead::Ok : AckRead::Failed;
        }
        if (line.size() > 16) return AckRead::Failed;
    }
}

constexpr size_t kMaxActivationTokenBytes = 4096;
constexpr size_t kMaxCommandLineBytes = 16384;
constexpr char kActivationSeparator = '\t';

// Bounded client table: a local process that connects and never speaks must
// not be able to pin unbounded memory or file descriptors in the resident.
constexpr size_t kMaxPendingClients = 32;
// An idle connection (no data, or a complete exchange with the peer still
// open) is closed after this long. It is a one-shot deadline, not a polling
// interval: the main loop is otherwise asleep.
constexpr uint64_t kClientIdleTimeoutMs = 100;
// After hello the client may still be starting up or the main loop may be
// briefly busy before its command arrives; match the client's 500 ms budget.
constexpr uint64_t kClientPostHelloTimeoutMs = 500;
// A peer that sends commands faster than it reads replies is disconnected
// once its queued response crosses this bound.
constexpr size_t kMaxPendingOutputBytes = 256 * 1024;

uint64_t steadyNowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

bool parseHelloLine(const std::string& line, std::string* version,
                    int* protocol, std::string* configPath) {
    if (version) version->clear();
    if (protocol) *protocol = 0;
    if (configPath) configPath->clear();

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

struct SingleInstance::Client {
    UniqueFd fd;
    std::string input;
    std::string output;
    size_t outputSent = 0;
    uint64_t deadlineMs = 0;
    bool eof = false;
    bool handshakeDone = false;

    uint64_t idleTimeoutMs() const {
        return handshakeDone ? kClientPostHelloTimeoutMs
                             : kClientIdleTimeoutMs;
    }
};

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
    return readAck(fd.get()) == AckRead::Ok;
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

    return parseHelloLine(line, version, protocol, configPath);
}

SendOutcome SingleInstance::sendCompatibleCommand(
    const std::string& path, std::string_view command, std::string* version,
    int* protocol, std::string* configPath, std::string_view activationToken) {
    if (version) version->clear();
    if (protocol) *protocol = 0;
    if (configPath) configPath->clear();

    // One connection for the whole exchange: connect, ask hello, and when the
    // protocol matches send the command on the same socket. The old flow
    // opened three connections and waited a poll period for the hello reply
    // and again for the ack; an absent listener is now the only connect.
    UniqueFd fd = connectClient(path);
    if (!fd) return SendOutcome::NoInstance;

    if (!sendAll(fd.get(), "hello\n")) {
        return SendOutcome::Incompatible;
    }
    setRecvTimeout(fd.get(), 500 * 1000);  // 500 ms
    std::string line;
    if (!readLine(fd.get(), 4096, &line)) return SendOutcome::Incompatible;

    std::string reportedVersion;
    int reportedProtocol = 0;
    std::string reportedConfigPath;
    if (!parseHelloLine(line, &reportedVersion, &reportedProtocol,
                        &reportedConfigPath)) {
        // A legacy daemon answers "ok" to every line instead of naming a
        // protocol; treat that as incompatible rather than delivering blindly.
        return SendOutcome::Incompatible;
    }

    if (version) *version = reportedVersion;
    if (protocol) *protocol = reportedProtocol;
    if (configPath) *configPath = reportedConfigPath;
    if (reportedProtocol != kProtocolVersion) return SendOutcome::Incompatible;

    std::string commandLine(command);
    if (usableActivationToken(activationToken)) {
        commandLine.push_back(kActivationSeparator);
        appendHex(&commandLine, activationToken);
    }
    commandLine.push_back('\n');
    size_t sent = 0;
    const bool sendOk = sendAllTracked(fd.get(), commandLine, &sent);
    if (sendOk) {
        const AckRead ack = readAck(fd.get());
        if (ack == AckRead::Ok) return SendOutcome::Sent;
        if (ack == AckRead::Failed) return SendOutcome::Failed;
        // AckRead::Closed: a protocol-compatible daemon built before
        // same-connection commands closes the socket after answering hello.
        // Fall back to the command-only path below.
    } else if (sent > 0) {
        // Part of the command may have reached the peer; retrying could
        // execute it twice.
        return SendOutcome::Failed;
    }

    // The old daemon closed before accepting this command, so a second
    // connection cannot duplicate it.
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
    clients_.clear();
    fd_.reset();
    if (!path_.empty()) {
        ::unlink(path_.c_str());
        path_.clear();
    }
}

void SingleInstance::poll(
    const std::function<void(std::string_view, std::string_view)>& cb) {
    if (!fd_) return;
    const uint64_t now = steadyNowMs();

    // Accept everything queued on the listener. Each client is bounded by the
    // fixed table: excess connections are closed at once instead of growing a
    // queue or stalling the event loop.
    for (;;) {
        UniqueFd accepted(::accept(fd_.get(), nullptr, nullptr));
        if (!accepted) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK &&
                errno != ECONNABORTED) {
                logWarn("ipc: accept(): {}", std::strerror(errno));
            }
            break;
        }
        if (clients_.size() >= kMaxPendingClients) {
            logDebug("ipc: client table full; rejecting connection");
            continue;
        }
        suppressSigPipe(accepted.get());
        (void)setCloexec(accepted.get());
        const int flags = ::fcntl(accepted.get(), F_GETFL, 0);
        if (flags < 0 ||
            ::fcntl(accepted.get(), F_SETFL, flags | O_NONBLOCK) != 0) {
            logWarn("ipc: fcntl(O_NONBLOCK): {}", std::strerror(errno));
            continue;
        }
        Client client;
        client.fd = std::move(accepted);
        client.deadlineMs = now + kClientIdleTimeoutMs;
        clients_.push_back(std::move(client));
    }

    auto processLine = [&](Client& client, std::string_view line) {
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) return;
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
            return;
        }
        if (command == "hello") {
            // Read-only handshake: it must never reach the app, so a probing
            // client cannot trigger a command. The connection stays open for
            // a following command on the same socket.
            client.output += helloResponse(configPath_);
            client.output.push_back('\n');
            client.handshakeDone = true;
            client.deadlineMs = steadyNowMs() + client.idleTimeoutMs();
            logDebug("ipc: hello handshake served");
            return;
        }
        if (cb) cb(command, activationToken);
        client.output += "ok\n";
    };

    auto processBuffered = [&](Client& client, bool eof) {
        size_t start = 0;
        while (start < client.input.size()) {
            const size_t newline = client.input.find('\n', start);
            if (newline == std::string::npos) {
                const size_t remaining = client.input.size() - start;
                if (!eof && remaining < kMaxCommandLineBytes) break;
                // A partial line at EOF or at the line cap is still accepted
                // as a command, but never more than the documented cap.
                const size_t len =
                    std::min(remaining, kMaxCommandLineBytes);
                if (remaining > kMaxCommandLineBytes) {
                    logWarn("ipc: command line exceeds {} bytes; truncated",
                            kMaxCommandLineBytes);
                }
                processLine(client,
                            std::string_view(client.input).substr(start, len));
                start = client.input.size();
                break;
            }
            const size_t len = newline - start;
            if (len > kMaxCommandLineBytes) {
                logWarn("ipc: command line exceeds {} bytes; truncated",
                        kMaxCommandLineBytes);
            }
            processLine(client,
                        std::string_view(client.input)
                            .substr(start, std::min(len, kMaxCommandLineBytes)));
            start = newline + 1;
            if (client.output.size() > kMaxPendingOutputBytes) break;
        }
        if (start > 0) client.input.erase(0, start);
    };

    char buffer[4096];
    for (size_t i = 0; i < clients_.size();) {
        Client& client = clients_[i];
        bool closed = false;
        bool readBudgetLeft = true;
        constexpr size_t kMaxReadPerPoll = 64 * 1024;
        size_t readTotal = 0;
        while (!closed && !client.eof && readBudgetLeft) {
            const ssize_t n =
                ::recv(client.fd.get(), buffer, sizeof(buffer), 0);
            if (n > 0) {
                client.input.append(buffer, static_cast<size_t>(n));
                readTotal += static_cast<size_t>(n);
                client.deadlineMs = now + client.idleTimeoutMs();
                if (readTotal >= kMaxReadPerPoll) readBudgetLeft = false;
                continue;
            }
            if (n == 0) {
                client.eof = true;
                break;
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            closed = true;
        }
        processBuffered(client, client.eof || closed);
        if (!closed && client.output.size() > kMaxPendingOutputBytes) {
            closed = true;
        }

        // Flush responses in order. A partial write leaves the remainder
        // queued and pollFds() reports the descriptor writable.
        while (!closed && client.outputSent < client.output.size()) {
            const std::string_view pending(
                client.output.data() + client.outputSent,
                client.output.size() - client.outputSent);
#ifdef MSG_NOSIGNAL
            const ssize_t n = ::send(client.fd.get(), pending.data(),
                                     pending.size(), MSG_NOSIGNAL);
#else
            const ssize_t n =
                ::send(client.fd.get(), pending.data(), pending.size(), 0);
#endif
            if (n > 0) {
                client.outputSent += static_cast<size_t>(n);
                client.deadlineMs = now + client.idleTimeoutMs();
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            closed = true;
        }
        if (!closed && client.outputSent >= client.output.size()) {
            client.output.clear();
            client.outputSent = 0;
        }

        if (!closed && client.eof && client.output.empty()) closed = true;
        if (!closed && now >= client.deadlineMs) closed = true;

        if (closed) {
            clients_.erase(clients_.begin() + static_cast<ptrdiff_t>(i));
            continue;
        }
        ++i;
    }
}

void SingleInstance::pollFds(std::vector<PollFd>* out) const {
    if (!out) return;
    out->clear();
    if (!fd_) return;
    out->push_back(PollFd{fd_.get(), true, false});
    for (const Client& client : clients_) {
        const bool read = !client.eof;
        const bool write = client.outputSent < client.output.size();
        if (!read && !write) continue;
        out->push_back(PollFd{client.fd.get(), read, write});
    }
}

std::optional<int64_t> SingleInstance::nextTimeoutMs() const {
    if (clients_.empty()) return std::nullopt;
    uint64_t earliest = clients_.front().deadlineMs;
    for (const Client& client : clients_) {
        earliest = std::min(earliest, client.deadlineMs);
    }
    const uint64_t now = steadyNowMs();
    if (earliest <= now) return 0;
    return static_cast<int64_t>(earliest - now);
}

}  // namespace pt
