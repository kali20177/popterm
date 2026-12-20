// SingleInstance IPC: hello handshake, protocol negotiation, rejection of a
// legacy daemon that only answers "ok", and socket fd ownership/lifecycle.
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "app/Activation.h"
#include "app/SingleInstance.h"

using namespace pt;

// The listener owns a socket fd, so it must stay a single-owner handle:
// never copied, never moved out from under the event loop.
static_assert(!std::is_copy_constructible_v<SingleInstance>);
static_assert(!std::is_copy_assignable_v<SingleInstance>);
static_assert(!std::is_move_constructible_v<SingleInstance>);
static_assert(!std::is_move_assignable_v<SingleInstance>);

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

// Unique directory under /tmp; the socket lives inside it, so teardown is one
// unlink plus one rmdir.
std::string makeTempSocketPath() {
    char tmpl[] = "/tmp/popterm-ipc-XXXXXX";
    char* dir = ::mkdtemp(tmpl);
    if (dir == nullptr) return {};
    return std::string(dir) + "/ipc.sock";
}

void removeTempSocket(const std::string& path) {
    if (path.empty()) return;
    ::unlink(path.c_str());
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) ::rmdir(path.substr(0, slash).c_str());
}

bool fillAddress(const std::string& path, sockaddr_un* addr) {
    if (path.empty() || path.size() >= sizeof(addr->sun_path)) return false;
    std::memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    std::memcpy(addr->sun_path, path.c_str(), path.size() + 1);
    return true;
}

// Raw blocking client connected to a listening SingleInstance; -1 on failure.
int connectClient(const std::string& path) {
    sockaddr_un addr{};
    if (!fillAddress(path, &addr)) return -1;
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) !=
        0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool sendRaw(int fd, std::string_view data) {
    size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t n =
            ::send(fd, data.data() + offset, data.size() - offset, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        offset += static_cast<size_t>(n);
    }
    return true;
}

bool waitReadable(int fd, int timeoutMs) {
    pollfd pfd{fd, POLLIN, 0};
    const int ready = ::poll(&pfd, 1, timeoutMs);
    return ready > 0 && (pfd.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
}

// Reads until at least wantBytes arrived or the timeout expires; returns what
// was read (empty on timeout/EOF before data).
std::string readAtLeast(int fd, size_t wantBytes, int timeoutMs) {
    std::string out;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    while (out.size() < wantBytes) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        const int remaining = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                  now)
                .count());
        if (!waitReadable(fd, remaining > 0 ? remaining : 1)) break;
        char buffer[512];
        const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
        if (n > 0) {
            out.append(buffer, static_cast<size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    return out;
}

std::string readLineFromFd(int fd, int timeoutMs) {
    std::string out;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    for (;;) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) break;
        const int remaining = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline -
                                                                  now)
                .count());
        if (!waitReadable(fd, remaining > 0 ? remaining : 1)) break;
        char ch = 0;
        const ssize_t n = ::recv(fd, &ch, 1, 0);
        if (n <= 0) break;
        if (ch == '\n') break;
        out.push_back(ch);
    }
    if (!out.empty() && out.back() == '\r') out.pop_back();
    return out;
}

// Minimal fake daemon: answers `hello` with helloReply and every other line
// with "ok", and records whether it ever received anything other than `hello`.
// A gated client that refuses an incompatible daemon must send only the
// handshake, so sawCommand() staying false proves the command was not
// delivered.
class FakeServer {
public:
    FakeServer(const std::string& path, std::string helloReply)
        : helloReply_(std::move(helloReply)) {
        sockaddr_un addr{};
        if (!fillAddress(path, &addr)) return;

        listenFd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (listenFd_ < 0) return;
        if (::bind(listenFd_, reinterpret_cast<const sockaddr*>(&addr),
                   sizeof(addr)) != 0 ||
            ::listen(listenFd_, 8) != 0) {
            ::close(listenFd_);
            listenFd_ = -1;
            return;
        }
        const int flags = ::fcntl(listenFd_, F_GETFL, 0);
        if (flags < 0 ||
            ::fcntl(listenFd_, F_SETFL, flags | O_NONBLOCK) != 0) {
            ::close(listenFd_);
            listenFd_ = -1;
            return;
        }
        thread_ = std::thread([this] { run(); });
    }

    ~FakeServer() {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
        if (listenFd_ >= 0) ::close(listenFd_);
    }

    FakeServer(const FakeServer&) = delete;
    FakeServer& operator=(const FakeServer&) = delete;

    bool ok() const { return listenFd_ >= 0; }
    bool sawCommand() const { return sawCommand_.load(); }
    int hellos() const { return hellos_.load(); }
    int accepts() const { return accepts_.load(); }
    std::string lastLine() const {
        std::lock_guard<std::mutex> lock(lineMutex_);
        return lastLine_;
    }

private:
    void run() {
        while (!stop_.load()) {
            const int client = ::accept(listenFd_, nullptr, nullptr);
            if (client < 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            accepts_.fetch_add(1);
            // On macOS/BSD an accepted socket inherits O_NONBLOCK from the
            // non-blocking listener. A just-connected client may not have sent
            // its line yet, so a non-blocking recv() would see EAGAIN and the
            // request would be misread. Make the accepted socket blocking.
            const int clientFlags = ::fcntl(client, F_GETFL, 0);
            if (clientFlags >= 0) {
                (void)::fcntl(client, F_SETFL, clientFlags & ~O_NONBLOCK);
            }
            char buffer[64] = {};
            const ssize_t n = ::recv(client, buffer, sizeof(buffer) - 1, 0);
            bool isHello = false;
            if (n > 0) {
                const std::string_view line(buffer, static_cast<size_t>(n));
                {
                    std::lock_guard<std::mutex> lock(lineMutex_);
                    lastLine_.assign(line);
                }
                isHello = line.find("hello") != std::string_view::npos;
                if (isHello) {
                    hellos_.fetch_add(1);
                } else {
                    sawCommand_.store(true);
                }
            }
            const std::string_view reply =
                isHello ? std::string_view(helloReply_)
                        : std::string_view("ok\n");
            (void)::send(client, reply.data(), reply.size(), 0);
            ::close(client);
        }
    }

    std::string helloReply_;
    int listenFd_ = -1;
    std::atomic<bool> stop_{false};
    std::atomic<bool> sawCommand_{false};
    std::atomic<int> hellos_{0};
    std::atomic<int> accepts_{0};
    mutable std::mutex lineMutex_;
    std::string lastLine_;
    std::thread thread_;
};

// Protocol-3 daemon that supports the single-connection exchange: after
// answering hello it keeps the same socket open for one command and its ok.
// Records the number of accepted connections and every line received so the
// client test can assert the handshake was reused instead of repeated.
class ReuseServer {
public:
    explicit ReuseServer(const std::string& path) {
        sockaddr_un addr{};
        if (!fillAddress(path, &addr)) return;
        listenFd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (listenFd_ < 0) return;
        if (::bind(listenFd_, reinterpret_cast<const sockaddr*>(&addr),
                   sizeof(addr)) != 0 ||
            ::listen(listenFd_, 8) != 0) {
            ::close(listenFd_);
            listenFd_ = -1;
            return;
        }
        const int flags = ::fcntl(listenFd_, F_GETFL, 0);
        if (flags < 0 ||
            ::fcntl(listenFd_, F_SETFL, flags | O_NONBLOCK) != 0) {
            ::close(listenFd_);
            listenFd_ = -1;
            return;
        }
        thread_ = std::thread([this] { run(); });
    }

    ~ReuseServer() {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
        if (listenFd_ >= 0) ::close(listenFd_);
    }

    ReuseServer(const ReuseServer&) = delete;
    ReuseServer& operator=(const ReuseServer&) = delete;

    bool ok() const { return listenFd_ >= 0; }
    int connections() const { return connections_.load(); }
    std::vector<std::string> lines() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return lines_;
    }
    bool sawCommand() const { return sawCommand_.load(); }

private:
    bool readLine(int fd, std::string* line) {
        line->clear();
        for (;;) {
            char ch = 0;
            const ssize_t n = ::recv(fd, &ch, 1, 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (n == 0) return false;
            if (ch == '\n') return true;
            line->push_back(ch);
            if (line->size() > 4096) return false;
        }
    }

    void run() {
        while (!stop_.load()) {
            const int client = ::accept(listenFd_, nullptr, nullptr);
            if (client < 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            connections_.fetch_add(1);
            const int flags = ::fcntl(client, F_GETFL, 0);
            if (flags >= 0) {
                (void)::fcntl(client, F_SETFL, flags & ~O_NONBLOCK);
            }
            timeval timeout{};
            timeout.tv_sec = 2;
            (void)::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                               sizeof(timeout));
            std::string line;
            while (!stop_.load() && readLine(client, &line)) {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    lines_.push_back(line);
                }
                if (line == "hello") {
                    const std::string reply =
                        SingleInstance::helloResponse("/tmp/reuse config.toml") +
                        "\n";
                    (void)sendRaw(client, reply);
                } else {
                    sawCommand_.store(true);
                    (void)sendRaw(client, "ok\n");
                }
            }
            ::close(client);
        }
    }

    int listenFd_ = -1;
    std::atomic<bool> stop_{false};
    std::atomic<bool> sawCommand_{false};
    std::atomic<int> connections_{0};
    mutable std::mutex mutex_;
    std::vector<std::string> lines_;
    std::thread thread_;
};

// Compatible protocol-3 daemon that reads hello + one command on the same
// connection, then replies with a truncated acknowledgement and closes. The
// client must not retry the command on a second connection.
class PartialAckServer {
public:
    explicit PartialAckServer(const std::string& path) {
        sockaddr_un addr{};
        if (!fillAddress(path, &addr)) return;
        listenFd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (listenFd_ < 0) return;
        if (::bind(listenFd_, reinterpret_cast<const sockaddr*>(&addr),
                   sizeof(addr)) != 0 ||
            ::listen(listenFd_, 8) != 0) {
            ::close(listenFd_);
            listenFd_ = -1;
            return;
        }
        const int flags = ::fcntl(listenFd_, F_GETFL, 0);
        if (flags < 0 ||
            ::fcntl(listenFd_, F_SETFL, flags | O_NONBLOCK) != 0) {
            ::close(listenFd_);
            listenFd_ = -1;
            return;
        }
        thread_ = std::thread([this] { run(); });
    }

    ~PartialAckServer() {
        stop_.store(true);
        if (thread_.joinable()) thread_.join();
        if (listenFd_ >= 0) ::close(listenFd_);
    }

    PartialAckServer(const PartialAckServer&) = delete;
    PartialAckServer& operator=(const PartialAckServer&) = delete;

    bool ok() const { return listenFd_ >= 0; }
    int connections() const { return connections_.load(); }
    int commands() const { return commands_.load(); }

private:
    static bool readLine(int fd, std::string* line) {
        line->clear();
        for (;;) {
            char ch = 0;
            const ssize_t n = ::recv(fd, &ch, 1, 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (n == 0) return false;
            if (ch == '\n') return true;
            line->push_back(ch);
            if (line->size() > 4096) return false;
        }
    }

    void run() {
        while (!stop_.load()) {
            const int client = ::accept(listenFd_, nullptr, nullptr);
            if (client < 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            connections_.fetch_add(1);
            const int flags = ::fcntl(client, F_GETFL, 0);
            if (flags >= 0) {
                (void)::fcntl(client, F_SETFL, flags & ~O_NONBLOCK);
            }
            timeval timeout{};
            timeout.tv_sec = 2;
            (void)::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                               sizeof(timeout));
            std::string line;
            if (readLine(client, &line) && line == "hello") {
                const std::string reply = SingleInstance::helloResponse() + "\n";
                (void)sendRaw(client, reply);
                if (readLine(client, &line)) {
                    commands_.fetch_add(1);
                }
                (void)sendRaw(client, std::string_view("o", 1));
            }
            ::close(client);
        }
    }

    int listenFd_ = -1;
    std::atomic<bool> stop_{false};
    std::atomic<int> connections_{0};
    std::atomic<int> commands_{0};
    std::thread thread_;
};

// A partial acknowledgement must not cause a retry: retrying could execute a
// command the daemon already accepted.
void testPartialAckIsNotRetried() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;
    {
        PartialAckServer server(path);
        CHECK(server.ok());
        if (server.ok()) {
            const SendOutcome outcome =
                SingleInstance::sendCompatibleCommand(path, "reload");
            CHECK(outcome == SendOutcome::Failed);
            CHECK(server.connections() == 1);
            CHECK(server.commands() == 1);
        }
    }
    removeTempSocket(path);
}

// After hello the same-connection client gets the full 500 ms command grace,
// not the 100 ms silent-client timeout.
void testPostHelloCommandGrace() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    SingleInstance server;
    std::string err;
    if (!server.listen(path, &err)) {
        CHECK(false);
        removeTempSocket(path);
        return;
    }
    const int client = connectClient(path);
    CHECK(client >= 0);
    if (client >= 0) {
        CHECK(sendRaw(client, "hello\n"));
        std::vector<std::string> received;
        server.poll([&](std::string_view cmd, std::string_view) {
            received.emplace_back(cmd);
        });
        const std::string hello = readLineFromFd(client, 1000);
        CHECK(hello.rfind("popterm ", 0) == 0);
        const std::optional<int64_t> deadline = server.nextTimeoutMs();
        CHECK(deadline.has_value() && *deadline > 300);

        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        server.poll([&](std::string_view cmd, std::string_view) {
            received.emplace_back(cmd);
        });
        std::vector<SingleInstance::PollFd> fds;
        server.pollFds(&fds);
        CHECK(fds.size() == 2);  // listener + kept client

        CHECK(sendRaw(client, "show\n"));
        server.poll([&](std::string_view cmd, std::string_view) {
            received.emplace_back(cmd);
        });
        CHECK(received.size() == 1);
        if (received.size() == 1) CHECK(received[0] == "show");
        CHECK(readLineFromFd(client, 1000) == "ok");
        ::close(client);
    }
    server.close();
    removeTempSocket(path);
}

// "popterm <version> protocol <n>" and, since protocol 2, an optional
// " config <path>" trailer whose path is the raw rest of the line.
void testHelloResponse() {
    CHECK(SingleInstance::kProtocolVersion == 3);

    const std::string hello = SingleInstance::helloResponse();
    const std::string prefix = "popterm ";
    CHECK(hello.rfind(prefix, 0) == 0);

    const std::string suffix =
        " protocol " + std::to_string(SingleInstance::kProtocolVersion);
    const size_t protocolPos = hello.find(suffix);
    CHECK(protocolPos != std::string::npos);
    CHECK(protocolPos == hello.size() - suffix.size());
    CHECK(hello.find(" config ") == std::string::npos);

    if (protocolPos != std::string::npos && protocolPos >= prefix.size()) {
        const std::string version =
            hello.substr(prefix.size(), protocolPos - prefix.size());
        CHECK(!version.empty());
        CHECK(version.find(' ') == std::string::npos);
    }

    CHECK(SingleInstance::helloResponse("/tmp/plain/config.toml") ==
          hello + " config /tmp/plain/config.toml");
    // Spaces belong to the path: it is not tokenised.
    CHECK(SingleInstance::helloResponse("/tmp/two words/config.toml") ==
          hello + " config /tmp/two words/config.toml");
}

// Nobody listening is an ordinary answer: NoInstance, never a send or crash.
// Every client helper treats the missing socket as a plain miss.
void testNoListenerIsNoInstance() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    CHECK(!SingleInstance::probe(path));
    CHECK(!SingleInstance::sendCommand(path, "show"));

    std::string version = "stale";
    int protocol = 42;
    CHECK(!SingleInstance::queryProtocol(path, &version, &protocol));
    CHECK(version.empty());
    CHECK(protocol == 0);
    CHECK(!SingleInstance::probe(path));

    version = "stale";
    protocol = 42;
    const SendOutcome outcome =
        SingleInstance::sendCompatibleCommand(path, "show", &version, &protocol);
    CHECK(outcome == SendOutcome::NoInstance);
    CHECK(version.empty());
    CHECK(protocol == 0);
    CHECK(!SingleInstance::probe(path));

    removeTempSocket(path);
}

// fd() follows the socket through listen/close: valid while listening, -1
// afterwards, and a second close() (or a poll() with no listener) is a no-op.
void testListenCloseLifecycle() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    SingleInstance server;
    CHECK(server.fd() == -1);

    // Polling before listen() must be safe and must not touch the callback.
    int polls = 0;
    server.poll([&](std::string_view, std::string_view) { ++polls; });
    CHECK(polls == 0);
    CHECK(server.fd() == -1);

    std::string err;
    CHECK(server.listen(path, &err));
    if (server.fd() < 0) {
        std::fprintf(stderr, "ipc: listen failed: %s\n", err.c_str());
        removeTempSocket(path);
        return;
    }
    CHECK(server.fd() >= 0);

    // The listening fd is real and cloexec-marked, like before the migration.
    const int listening = server.fd();
    CHECK(::fcntl(listening, F_GETFD) >= 0);
    CHECK((::fcntl(listening, F_GETFD) & FD_CLOEXEC) != 0);

    server.close();
    CHECK(server.fd() == -1);
    // close() must have closed the descriptor exactly once.
    errno = 0;
    const int flagsAfterClose = ::fcntl(listening, F_GETFD);
    const int closeErrno = errno;
    CHECK(flagsAfterClose < 0);
    CHECK(closeErrno == EBADF);
    CHECK(!SingleInstance::probe(path));

    // A second close() is a no-op.
    server.close();
    CHECK(server.fd() == -1);

    // Listen again on the same path after close(); the instance is reusable.
    CHECK(server.listen(path, &err));
    CHECK(server.fd() >= 0);
    server.close();
    CHECK(server.fd() == -1);

    removeTempSocket(path);
}

// A failed listen() closes whatever it created and must not keep a stale fd.
void testListenFailureLeavesNoFd() {
    // bind() fails because the parent directory does not exist.
    const std::string path = "/tmp/popterm-ipc-no-such-dir-" +
                             std::to_string(static_cast<long long>(::getpid())) +
                             "/ipc.sock";
    SingleInstance server;
    std::string err;
    CHECK(!server.listen(path, &err));
    CHECK(server.fd() == -1);
    CHECK(err.find("bind(") != std::string::npos);
}

// Refusing a path owned by a live instance must leave that instance's socket
// alone: no unlink, no fd of our own.
void testListenRefusesLiveInstance() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    SingleInstance live;
    std::string err;
    CHECK(live.listen(path, &err));
    if (live.fd() < 0) {
        std::fprintf(stderr, "ipc: listen failed: %s\n", err.c_str());
        removeTempSocket(path);
        return;
    }

    SingleInstance second;
    std::string secondErr;
    CHECK(!second.listen(path, &secondErr));
    CHECK(second.fd() == -1);
    CHECK(!secondErr.empty());

    // The live socket file survives and still answers; destroying the refused
    // instance must not unlink a path it never owned.
    CHECK(::access(path.c_str(), F_OK) == 0);
    CHECK(SingleInstance::probe(path));
    CHECK(second.fd() == -1);
    CHECK(::access(path.c_str(), F_OK) == 0);

    live.close();
    CHECK(live.fd() == -1);
    CHECK(!SingleInstance::probe(path));
    removeTempSocket(path);
}

void testRoundTripWithRealServer() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    SingleInstance server;
    std::string err;
    CHECK(server.listen(path, &err));
    CHECK(server.fd() >= 0);
    if (server.fd() < 0) {
        std::fprintf(stderr, "ipc: listen failed: %s\n", err.c_str());
        removeTempSocket(path);
        return;
    }
    const std::string daemonConfig = "/tmp/popterm ipc test/config.toml";
    server.setConfigPath(daemonConfig);

    std::atomic<bool> stop{false};
    std::atomic<bool> polling{false};
    std::atomic<int> commands{0};
    std::thread poller([&] {
        polling.store(true);
        while (!stop.load()) {
            server.poll([&](std::string_view line, std::string_view) {
                if (line == "show") commands.fetch_add(1);
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    // Wait for the poller to start, then give the handshake a few bounded
    // retries (each queryProtocol has its own short receive timeout).
    for (int waited = 0; waited < 200 && !polling.load(); ++waited) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    std::string version;
    int protocol = 0;
    std::string queriedConfig;
    bool handshakeOk = false;
    for (int attempt = 0; attempt < 3 && !handshakeOk; ++attempt) {
        handshakeOk = SingleInstance::queryProtocol(path, &version, &protocol,
                                                    &queriedConfig);
        if (!handshakeOk) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    CHECK(handshakeOk);
    CHECK(protocol == SingleInstance::kProtocolVersion);
    CHECK(!version.empty());
    CHECK(queriedConfig == daemonConfig);

    // Ordinary commands keep the callback + "ok" path.
    CHECK(SingleInstance::sendCommand(path, "show"));
    CHECK(commands.load() == 1);

    // The gated helper performs the same handshake and reports the daemon's
    // hello fields when the protocols match.
    std::string compatVersion;
    int compatProtocol = 0;
    std::string compatConfig;
    CHECK(SingleInstance::sendCompatibleCommand(path, "show", &compatVersion,
                                                &compatProtocol,
                                                &compatConfig) ==
          SendOutcome::Sent);
    CHECK(compatVersion == version);
    CHECK(compatProtocol == SingleInstance::kProtocolVersion);
    CHECK(compatConfig == daemonConfig);
    CHECK(commands.load() == 2);

    stop.store(true);
    poller.join();
    server.close();
    removeTempSocket(path);
}

// A peer that connects and sends nothing must be closed without an "ok". The
// acknowledgement means "command accepted", and no command was sent; a false
// "ok" would make a probing client believe it triggered one.
void testSilentClientGetsNoAck() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    SingleInstance server;
    std::string err;
    CHECK(server.listen(path, &err));
    if (server.fd() < 0) {
        std::fprintf(stderr, "ipc: listen failed: %s\n", err.c_str());
        removeTempSocket(path);
        return;
    }

    std::atomic<bool> stop{false};
    std::atomic<int> commands{0};
    std::thread poller([&] {
        while (!stop.load()) {
            server.poll([&](std::string_view line, std::string_view) {
                if (line == "show") commands.fetch_add(1);
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    const int client = connectClient(path);
    CHECK(client >= 0);
    if (client >= 0) {
        timeval timeout{};
        timeout.tv_sec = 1;
        (void)::setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout,
                           sizeof(timeout));
        char buffer[16] = {};
        const ssize_t n = ::recv(client, buffer, sizeof(buffer), 0);
        // The listener times out after 100 ms and closes without writing.
        CHECK(n == 0);
        if (n > 0) {
            CHECK(std::string_view(buffer, static_cast<size_t>(n)) != "ok\n");
        }
        ::close(client);
    }

    // The normal command path is unaffected.
    CHECK(SingleInstance::sendCommand(path, "show"));
    CHECK(commands.load() == 1);

    stop.store(true);
    poller.join();
    server.close();
    removeTempSocket(path);
}

// A daemon from before the handshake answers every command with "ok". That is
// not a protocol reply and must never be treated as a match.
void testLegacyServerIsRejected() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        FakeServer legacy(path, "ok\n");
        CHECK(legacy.ok());
        if (!legacy.ok()) {
            removeTempSocket(path);
            return;
        }

        std::string version;
        int protocol = 0;
        CHECK(!SingleInstance::queryProtocol(path, &version, &protocol));
        CHECK(version.empty());
        CHECK(protocol == 0);

        // The gated send must classify the legacy daemon as incompatible and
        // must not deliver the command.
        version = "stale";
        protocol = 42;
        CHECK(SingleInstance::sendCompatibleCommand(path, "show", &version,
                                                    &protocol) ==
              SendOutcome::Incompatible);
        CHECK(version.empty());
        CHECK(protocol == 0);
        CHECK(!legacy.sawCommand());
        CHECK(legacy.hellos() >= 1);
    }
    removeTempSocket(path);
}

// A daemon that does name a protocol, but a different one, is incompatible
// too; the reported number is surfaced so the caller can ask for --restart.
void testDifferentProtocolIsIncompatible() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        FakeServer newer(path, "popterm 9.9 protocol 999\n");
        CHECK(newer.ok());
        if (!newer.ok()) {
            removeTempSocket(path);
            return;
        }

        std::string version;
        int protocol = 0;
        CHECK(SingleInstance::sendCompatibleCommand(path, "settings", &version,
                                                    &protocol) ==
              SendOutcome::Incompatible);
        CHECK(version == "9.9");
        CHECK(protocol == 999);
        CHECK(!newer.sawCommand());
    }
    removeTempSocket(path);
}

// The optional ` config ` trailer is parsed as the raw rest of the line, so a
// config path containing spaces survives the round trip.
void testQueryParsesConfigPathWithSpaces() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        // Spaces and a length that exceeds a short command line both belong to
        // the path; the hello reader must not truncate or reject it.
        const std::string advertised =
            "/tmp/popterm ipc dir/" + std::string(300, 'a') +
            "/config file.toml";
        FakeServer server(path,
                          SingleInstance::helloResponse(advertised) + "\n");
        CHECK(server.ok());
        if (!server.ok()) {
            removeTempSocket(path);
            return;
        }

        std::string version;
        int protocol = 0;
        std::string configPath = "stale";
        CHECK(SingleInstance::queryProtocol(path, &version, &protocol,
                                            &configPath));
        CHECK(protocol == SingleInstance::kProtocolVersion);
        CHECK(!version.empty());
        CHECK(configPath == advertised);
        CHECK(!server.sawCommand());
    }
    removeTempSocket(path);
}

// A daemon advertising a different config file: `reload` would re-read that
// other file, so the import flow reports a mismatch and sends nothing.
void testImportDecisionDifferentConfig() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        const std::string dir =
            path.substr(0, path.find_last_of('/'));
        const std::string patched = dir + "/patched config.toml";
        const std::string daemon = dir + "/daemon config.toml";
        FakeServer server(path, SingleInstance::helloResponse(daemon) + "\n");
        CHECK(server.ok());
        if (!server.ok()) {
            removeTempSocket(path);
            return;
        }

        const ImportReloadDecision decision =
            SingleInstance::importReloadDecision(path, patched);
        CHECK(decision.action == ImportReload::ConfigMismatch);
        CHECK(decision.daemonConfigPath == daemon);
        CHECK(decision.protocol == SingleInstance::kProtocolVersion);
        CHECK(!decision.version.empty());
        CHECK(!server.sawCommand());
        CHECK(server.hellos() >= 1);
    }
    removeTempSocket(path);
}

// The same config file (after normalisation) keeps the best-effort reload: the
// decision says Reload and the gated send delivers exactly one `reload`.
void testImportDecisionSameConfig() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        const std::string dir =
            path.substr(0, path.find_last_of('/'));
        const std::string patched = dir + "/config.toml";
        // Same file, different spelling: the daemon's path goes through ".".
        FakeServer server(
            path, SingleInstance::helloResponse(dir + "/./config.toml") + "\n");
        CHECK(server.ok());
        if (!server.ok()) {
            removeTempSocket(path);
            return;
        }

        const ImportReloadDecision decision =
            SingleInstance::importReloadDecision(path, patched);
        CHECK(decision.action == ImportReload::Reload);
        CHECK(!server.sawCommand());

        std::string version;
        int protocol = 0;
        std::string daemonConfig;
        CHECK(SingleInstance::sendCompatibleCommand(
                  path, "reload", &version, &protocol, &daemonConfig) ==
              SendOutcome::Sent);
        CHECK(daemonConfig == dir + "/./config.toml");
        CHECK(server.sawCommand());
    }
    removeTempSocket(path);
}

// A compatible daemon that reports no config file has nothing to compare; keep
// the old best-effort reload instead of refusing it.
void testImportDecisionNoConfigReported() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        FakeServer server(path, SingleInstance::helloResponse() + "\n");
        CHECK(server.ok());
        if (!server.ok()) {
            removeTempSocket(path);
            return;
        }

        const ImportReloadDecision decision =
            SingleInstance::importReloadDecision(path, "/tmp/config.toml");
        CHECK(decision.action == ImportReload::Reload);
        CHECK(decision.daemonConfigPath.empty());
        CHECK(!server.sawCommand());

        std::string version;
        int protocol = 0;
        CHECK(SingleInstance::sendCompatibleCommand(path, "reload", &version,
                                                    &protocol) ==
              SendOutcome::Sent);
        CHECK(server.sawCommand());
    }
    removeTempSocket(path);
}

// A protocol 1 daemon has no config field: the hello still parses, but the
// protocol mismatch makes the import incompatible and no reload is sent.
void testImportDecisionOldProtocol() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        FakeServer old(path, "popterm 0.1 protocol 1\n");
        CHECK(old.ok());
        if (!old.ok()) {
            removeTempSocket(path);
            return;
        }

        std::string version;
        int protocol = 0;
        std::string configPath = "stale";
        CHECK(SingleInstance::queryProtocol(path, &version, &protocol,
                                            &configPath));
        CHECK(version == "0.1");
        CHECK(protocol == 1);
        CHECK(configPath.empty());

        const ImportReloadDecision decision =
            SingleInstance::importReloadDecision(path, "/tmp/config.toml");
        CHECK(decision.action == ImportReload::Incompatible);
        CHECK(decision.version == "0.1");
        CHECK(decision.protocol == 1);
        CHECK(decision.daemonConfigPath.empty());
        CHECK(!old.sawCommand());
    }
    removeTempSocket(path);
}

void testOldProtocolTwoIsRejected() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        FakeServer old(path, "popterm 1.2 protocol 2\n");
        CHECK(old.ok());
        if (!old.ok()) {
            removeTempSocket(path);
            return;
        }

        std::string version;
        int protocol = 0;
        CHECK(SingleInstance::sendCompatibleCommand(
                  path, "toggle", &version, &protocol, nullptr,
                  "activation-token") == SendOutcome::Incompatible);
        CHECK(version == "1.2");
        CHECK(protocol == 2);
        CHECK(!old.sawCommand());
    }
    removeTempSocket(path);
}

void testActivationTokenFromEnvironment() {
    ::unsetenv("XDG_ACTIVATION_TOKEN");
    CHECK(SingleInstance::activationTokenFromEnvironment().empty());

    ::setenv("XDG_ACTIVATION_TOKEN", "", 1);
    CHECK(SingleInstance::activationTokenFromEnvironment().empty());

    ::setenv("XDG_ACTIVATION_TOKEN", "portal-token-123", 1);
    CHECK(SingleInstance::activationTokenFromEnvironment() ==
          "portal-token-123");

    ::setenv("XDG_ACTIVATION_TOKEN", "bad\ttoken", 1);
    CHECK(SingleInstance::activationTokenFromEnvironment().empty());

    // The cold-start helper consumes the variable even when it is malformed,
    // so SDL's Wayland backend can never see and misapply it.
    ::setenv("XDG_ACTIVATION_TOKEN", "cold-start-token", 1);
    CHECK(SingleInstance::takeActivationTokenFromEnvironment() ==
          "cold-start-token");
    CHECK(::getenv("XDG_ACTIVATION_TOKEN") == nullptr);
    CHECK(SingleInstance::takeActivationTokenFromEnvironment().empty());

    ::setenv("XDG_ACTIVATION_TOKEN", "bad\ttoken", 1);
    CHECK(SingleInstance::takeActivationTokenFromEnvironment().empty());
    CHECK(::getenv("XDG_ACTIVATION_TOKEN") == nullptr);

    ::unsetenv("XDG_ACTIVATION_TOKEN");
}

// Cold-start token routing and pending-token rules: --settings targets the
// settings panel (never the popup behind it); only a not-yet-ready Wayland
// toplevel keeps a token pending.
void testActivationRoutingRules() {
    CHECK(coldStartActivationTarget("") == ActivationTarget::None);
    CHECK(coldStartActivationTarget("show") == ActivationTarget::Popup);
    CHECK(coldStartActivationTarget("toggle") == ActivationTarget::Popup);
    CHECK(coldStartActivationTarget("settings") == ActivationTarget::Settings);
    CHECK(coldStartActivationTarget("hide") == ActivationTarget::None);
    CHECK(coldStartActivationTarget("reload") == ActivationTarget::None);
    CHECK(coldStartActivationTarget("quit") == ActivationTarget::None);
    CHECK(coldStartActivationTarget("unknown") == ActivationTarget::None);

    CHECK(commandShowsWindow("show"));
    CHECK(commandShowsWindow("toggle"));
    CHECK(commandShowsWindow("settings"));
    CHECK(!commandShowsWindow("hide"));
    CHECK(!commandShowsWindow("reload"));
    CHECK(!commandShowsWindow("quit"));
    CHECK(!commandShowsWindow(""));

    CHECK(keepPendingActivationToken(ActivationOutcome::NotReady));
    CHECK(!keepPendingActivationToken(ActivationOutcome::Sent));
    CHECK(!keepPendingActivationToken(ActivationOutcome::Unavailable));
}

// The wire format carries a non-empty token hex-encoded after a tab; an empty
// token leaves the command byte-for-byte unchanged.
void testActivationTokenWireFormat() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        FakeServer server(path, SingleInstance::helloResponse() + "\n");
        CHECK(server.ok());
        if (!server.ok()) {
            removeTempSocket(path);
            return;
        }

        CHECK(SingleInstance::sendCompatibleCommand(path, "toggle") ==
              SendOutcome::Sent);
        CHECK(server.lastLine() == "toggle\n");

        CHECK(SingleInstance::sendCompatibleCommand(
                  path, "show", nullptr, nullptr, nullptr, "token-123") ==
              SendOutcome::Sent);
        CHECK(server.lastLine() == "show\t746f6b656e2d313233\n");

        CHECK(SingleInstance::sendCommand(path, "toggle", ""));
        CHECK(server.lastLine() == "toggle\n");

        CHECK(SingleInstance::sendCommand(path, "show", "a b"));
        CHECK(server.lastLine() == "show\t612062\n");
    }
    removeTempSocket(path);
}

// End-to-end socket path for every window-showing command, with and without a
// token: the daemon callback receives the decoded token beside the command.
void testCommandsWithAndWithoutActivationToken() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    SingleInstance server;
    std::string err;
    CHECK(server.listen(path, &err));
    if (server.fd() < 0) {
        std::fprintf(stderr, "ipc: listen failed: %s\n", err.c_str());
        removeTempSocket(path);
        return;
    }

    std::atomic<bool> stop{false};
    std::atomic<bool> polling{false};
    std::mutex mutex;
    std::vector<std::pair<std::string, std::string>> received;
    std::thread poller([&] {
        polling.store(true);
        while (!stop.load()) {
            server.poll([&](std::string_view command,
                            std::string_view activationToken) {
                std::lock_guard<std::mutex> lock(mutex);
                received.emplace_back(std::string(command),
                                      std::string(activationToken));
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });
    for (int waited = 0; waited < 200 && !polling.load(); ++waited) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    auto lastReceived = [&] {
        std::lock_guard<std::mutex> lock(mutex);
        return received.back();
    };
    const char* const commands[] = {"toggle", "show", "settings"};
    for (const char* command : commands) {
        CHECK(SingleInstance::sendCompatibleCommand(path, command) ==
              SendOutcome::Sent);
        {
            std::lock_guard<std::mutex> lock(mutex);
            CHECK(!received.empty());
        }
        if (!lastReceived().first.empty()) {
            const auto [gotCommand, gotToken] = lastReceived();
            CHECK(gotCommand == command);
            CHECK(gotToken.empty());
        }

        const std::string token = std::string(command) + " token with space %";
        CHECK(SingleInstance::sendCompatibleCommand(
                  path, command, nullptr, nullptr, nullptr, token) ==
              SendOutcome::Sent);
        const auto [gotCommand, gotToken] = lastReceived();
        CHECK(gotCommand == command);
        CHECK(gotToken == token);
    }

    stop.store(true);
    poller.join();
    server.close();
    removeTempSocket(path);
}

// a, ./a and the absolute form of the same file are the same config file;
// different files (and different protocols' empty spelling) are not.
// The new wire path reuses one connection: hello, then a command on the same
// socket. Commands on that connection stay in arrival order.
void testSingleConnectionHelloThenCommandsInOrder() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    SingleInstance server;
    std::string err;
    CHECK(server.listen(path, &err));
    if (server.fd() < 0) {
        removeTempSocket(path);
        return;
    }

    std::mutex receivedMutex;
    std::vector<std::string> received;
    std::atomic<bool> stop{false};
    std::thread poller([&] {
        while (!stop.load()) {
            server.poll([&](std::string_view command, std::string_view) {
                std::lock_guard<std::mutex> lock(receivedMutex);
                received.emplace_back(command);
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    const int client = connectClient(path);
    CHECK(client >= 0);
    if (client >= 0) {
        CHECK(sendRaw(client, "hello\n"));
        const std::string hello = readLineFromFd(client, 1000);
        CHECK(hello.rfind("popterm ", 0) == 0);
        CHECK(hello.find(" protocol " +
                         std::to_string(SingleInstance::kProtocolVersion)) !=
              std::string::npos);

        CHECK(sendRaw(client, "show\nhide\n"));
        CHECK(readLineFromFd(client, 1000) == "ok");
        CHECK(readLineFromFd(client, 1000) == "ok");

        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::seconds(2);
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(receivedMutex);
                if (received.size() >= 2) break;
            }
            if (std::chrono::steady_clock::now() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        {
            std::lock_guard<std::mutex> lock(receivedMutex);
            CHECK(received.size() == 2);
            if (received.size() == 2) {
                CHECK(received[0] == "show");
                CHECK(received[1] == "hide");
            }
        }
        ::close(client);
    }

    stop.store(true);
    poller.join();
    // The client closed; one poll cleans it up. Only the listener remains and
    // no client deadline is pending.
    server.poll([&](std::string_view, std::string_view) {
        CHECK(false);
    });
    std::vector<SingleInstance::PollFd> fds;
    server.pollFds(&fds);
    CHECK(fds.size() == 1);
    CHECK(!server.nextTimeoutMs().has_value());
    server.close();
    removeTempSocket(path);
}

// A client that connects and never sends a byte must not block the event
// loop or the command behind it. The stall is handled by the bounded client
// table and its one-shot idle deadline.
void testSilentClientDoesNotBlockMainLoop() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    SingleInstance server;
    std::string err;
    CHECK(server.listen(path, &err));
    if (server.fd() < 0) {
        removeTempSocket(path);
        return;
    }

    const int silent = connectClient(path);
    CHECK(silent >= 0);
    const int command = connectClient(path);
    CHECK(command >= 0);
    if (silent < 0 || command < 0) {
        if (silent >= 0) ::close(silent);
        if (command >= 0) ::close(command);
        server.close();
        removeTempSocket(path);
        return;
    }
    CHECK(sendRaw(command, "show\n"));

    std::vector<std::string> received;
    const auto start = std::chrono::steady_clock::now();
    server.poll([&](std::string_view cmd, std::string_view) {
        received.emplace_back(cmd);
    });
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CHECK(elapsed < std::chrono::milliseconds(60));
    CHECK(received.size() == 1);
    if (received.size() == 1) CHECK(received[0] == "show");
    CHECK(readLineFromFd(command, 1000) == "ok");

    std::vector<SingleInstance::PollFd> fds;
    server.pollFds(&fds);
    CHECK(fds.size() == 3);  // listener + silent client + command client
    const auto deadline = server.nextTimeoutMs();
    CHECK(deadline.has_value());
    if (deadline) CHECK(*deadline >= 0 && *deadline <= 100);

    ::close(command);
    // Wait for the silent connection's idle deadline to expire and close it.
    const auto waitDeadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    for (;;) {
        server.poll([&](std::string_view, std::string_view) {});
        server.pollFds(&fds);
        if (fds.size() == 1) break;
        if (std::chrono::steady_clock::now() >= waitDeadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(fds.size() == 1);
    CHECK(!server.nextTimeoutMs().has_value());
    // The silent peer closed without ever receiving a false "ok".
    CHECK(readAtLeast(silent, 1, 200).empty());
    ::close(silent);

    server.close();
    removeTempSocket(path);
}

// A partial line followed by a disconnect is still one command (legacy rule),
// the ack is delivered, and the client slot is released.
void testPartialCommandThenDisconnect() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    SingleInstance server;
    std::string err;
    CHECK(server.listen(path, &err));
    if (server.fd() < 0) {
        removeTempSocket(path);
        return;
    }

    const int client = connectClient(path);
    CHECK(client >= 0);
    if (client >= 0) {
        CHECK(sendRaw(client, "show"));
        CHECK(::shutdown(client, SHUT_WR) == 0);
        std::vector<std::string> received;
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
        for (;;) {
            server.poll([&](std::string_view cmd, std::string_view) {
                received.emplace_back(cmd);
            });
            if (!received.empty()) break;
            if (std::chrono::steady_clock::now() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        CHECK(received.size() == 1);
        if (received.size() == 1) CHECK(received[0] == "show");
        CHECK(readLineFromFd(client, 1000) == "ok");
        ::close(client);
    }
    server.poll([&](std::string_view, std::string_view) {});
    std::vector<SingleInstance::PollFd> fds;
    server.pollFds(&fds);
    CHECK(fds.size() == 1);
    CHECK(!server.nextTimeoutMs().has_value());
    server.close();
    removeTempSocket(path);
}

// Compatible clients do one hello+command on a single connection; a daemon
// that still closes after hello gets the command-only fallback on a second
// connection, with exactly one handshake and no lost command.
void testCompatibleCommandConnectionReuseAndFallback() {
    const std::string path = makeTempSocketPath();
    CHECK(!path.empty());
    if (path.empty()) return;

    {
        ReuseServer server(path);
        CHECK(server.ok());
        if (!server.ok()) {
            removeTempSocket(path);
            return;
        }
        std::string version;
        int protocol = 0;
        std::string configPath;
        CHECK(SingleInstance::sendCompatibleCommand(
                  path, "show", &version, &protocol, &configPath) ==
              SendOutcome::Sent);
        CHECK(!version.empty());
        CHECK(protocol == SingleInstance::kProtocolVersion);
        CHECK(configPath == "/tmp/reuse config.toml");
        CHECK(server.connections() == 1);
        CHECK(server.sawCommand());
        const std::vector<std::string> lines = server.lines();
        CHECK(lines.size() == 2);
        if (lines.size() == 2) {
            CHECK(lines[0] == "hello");
            CHECK(lines[1] == "show");
        }
    }
    removeTempSocket(path);

    const std::string oldPath = makeTempSocketPath();
    CHECK(!oldPath.empty());
    if (oldPath.empty()) return;
    {
        FakeServer old(oldPath, SingleInstance::helloResponse() + "\n");
        CHECK(old.ok());
        if (!old.ok()) {
            removeTempSocket(oldPath);
            return;
        }
        CHECK(SingleInstance::sendCompatibleCommand(oldPath, "toggle") ==
              SendOutcome::Sent);
        CHECK(old.hellos() == 1);
        CHECK(old.sawCommand());
        CHECK(old.accepts() == 2);
    }
    removeTempSocket(oldPath);
}

void testConfigPathsMatch() {
    CHECK(SingleInstance::configPathsMatch("", ""));
    CHECK(!SingleInstance::configPathsMatch("", "a"));
    CHECK(!SingleInstance::configPathsMatch("a", ""));
    CHECK(SingleInstance::configPathsMatch("a", "a"));
    CHECK(SingleInstance::configPathsMatch("a", "./a"));
    CHECK(SingleInstance::configPathsMatch("/tmp/x/../x/config.toml",
                                           "/tmp/x/config.toml"));
    CHECK(!SingleInstance::configPathsMatch("/tmp/x/config.toml",
                                            "/tmp/x/other.toml"));

    char tmpl[] = "/tmp/popterm-ipc-paths-XXXXXX";
    char* raw = ::mkdtemp(tmpl);
    CHECK(raw != nullptr);
    if (raw == nullptr) return;
    const std::filesystem::path dir(raw);
    const std::filesystem::path file = dir / "config.toml";
    const std::filesystem::path other = dir / "other.toml";

    const int fd = ::open(file.c_str(), O_CREAT | O_WRONLY, 0600);
    CHECK(fd >= 0);
    if (fd >= 0) ::close(fd);
    const int otherFd = ::open(other.c_str(), O_CREAT | O_WRONLY, 0600);
    CHECK(otherFd >= 0);
    if (otherFd >= 0) ::close(otherFd);

    const std::filesystem::path absolute = std::filesystem::absolute(file);
    std::error_code ec;
    const std::filesystem::path relative =
        std::filesystem::relative(absolute, ec);
    CHECK(!ec);
    CHECK(SingleInstance::configPathsMatch(file.string(), absolute.string()));
    if (!ec) {
        CHECK(SingleInstance::configPathsMatch(relative.string(),
                                               absolute.string()));
    }
    CHECK(SingleInstance::configPathsMatch(
        (dir / "." / "config.toml").string(), file.string()));
    CHECK(!SingleInstance::configPathsMatch(file.string(), other.string()));

    // Symlinks resolve to the same file when it exists.
    const std::filesystem::path link = dir / "link.toml";
    if (::symlink(file.c_str(), link.c_str()) == 0) {
        CHECK(SingleInstance::configPathsMatch(link.string(), file.string()));
    }

    ::unlink(link.c_str());
    ::unlink(other.c_str());
    ::unlink(file.c_str());
    ::rmdir(dir.c_str());
}

}  // namespace

int main() {
    // The fake legacy server writes to peers that may already have timed out;
    // a SIGPIPE must fail the check, not the whole process.
    (void)::signal(SIGPIPE, SIG_IGN);

    testHelloResponse();
    testNoListenerIsNoInstance();
    testListenCloseLifecycle();
    testListenFailureLeavesNoFd();
    testListenRefusesLiveInstance();
    testRoundTripWithRealServer();
    testSilentClientGetsNoAck();
    testSingleConnectionHelloThenCommandsInOrder();
    testSilentClientDoesNotBlockMainLoop();
    testPartialCommandThenDisconnect();
    testCompatibleCommandConnectionReuseAndFallback();
    testPartialAckIsNotRetried();
    testPostHelloCommandGrace();
    testLegacyServerIsRejected();
    testDifferentProtocolIsIncompatible();
    testOldProtocolTwoIsRejected();
    testActivationTokenFromEnvironment();
    testActivationRoutingRules();
    testActivationTokenWireFormat();
    testCommandsWithAndWithoutActivationToken();
    testQueryParsesConfigPathWithSpaces();
    testImportDecisionDifferentConfig();
    testImportDecisionSameConfig();
    testImportDecisionNoConfigReported();
    testImportDecisionOldProtocol();
    testConfigPathsMatch();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d ipc check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("ipc: all checks passed\n");
    return EXIT_SUCCESS;
}
