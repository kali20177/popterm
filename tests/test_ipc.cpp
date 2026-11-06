// SingleInstance IPC: hello handshake, protocol negotiation and rejection of a
// legacy daemon that only answers "ok".
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

#include "app/SingleInstance.h"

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

// "popterm <version> protocol <n>": the version must be a non-empty field and
// the protocol must be the constant, in that order.
void testHelloResponse() {
    const std::string hello = SingleInstance::helloResponse();
    const std::string prefix = "popterm ";
    CHECK(hello.rfind(prefix, 0) == 0);

    const std::string suffix =
        " protocol " + std::to_string(SingleInstance::kProtocolVersion);
    const size_t protocolPos = hello.find(suffix);
    CHECK(protocolPos != std::string::npos);
    CHECK(protocolPos == hello.size() - suffix.size());

    if (protocolPos == std::string::npos || protocolPos < prefix.size()) return;
    const std::string version =
        hello.substr(prefix.size(), protocolPos - prefix.size());
    CHECK(!version.empty());
    CHECK(version.find(' ') == std::string::npos);
}

void testRoundTripWithRealServer() {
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
    std::atomic<int> commands{0};
    std::thread poller([&] {
        polling.store(true);
        while (!stop.load()) {
            server.poll([&](std::string_view line) {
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
    bool handshakeOk = false;
    for (int attempt = 0; attempt < 3 && !handshakeOk; ++attempt) {
        handshakeOk = SingleInstance::queryProtocol(path, &version, &protocol);
        if (!handshakeOk) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    CHECK(handshakeOk);
    CHECK(protocol == SingleInstance::kProtocolVersion);
    CHECK(!version.empty());

    // Ordinary commands keep the callback + "ok" path.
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

    sockaddr_un addr{};
    const bool addressOk = fillAddress(path, &addr);
    CHECK(addressOk);
    if (!addressOk) {
        removeTempSocket(path);
        return;
    }

    const int listenFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(listenFd >= 0);
    if (listenFd < 0) {
        removeTempSocket(path);
        return;
    }
    CHECK(::bind(listenFd, reinterpret_cast<const sockaddr*>(&addr),
                 sizeof(addr)) == 0);
    CHECK(::listen(listenFd, 8) == 0);
    const int flags = ::fcntl(listenFd, F_GETFL, 0);
    CHECK(flags >= 0 && ::fcntl(listenFd, F_SETFL, flags | O_NONBLOCK) == 0);

    std::atomic<bool> stop{false};
    std::thread legacy([&] {
        while (!stop.load()) {
            const int client = ::accept(listenFd, nullptr, nullptr);
            if (client < 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            char buffer[64];
            (void)::recv(client, buffer, sizeof(buffer), 0);
            const std::string reply = "ok\n";
            (void)::send(client, reply.data(), reply.size(), 0);
            ::close(client);
        }
    });

    std::string version;
    int protocol = 0;
    CHECK(!SingleInstance::queryProtocol(path, &version, &protocol));
    CHECK(version.empty());
    CHECK(protocol == 0);

    stop.store(true);
    legacy.join();
    ::close(listenFd);
    removeTempSocket(path);
}

}  // namespace

int main() {
    // The fake legacy server writes to peers that may already have timed out;
    // a SIGPIPE must fail the check, not the whole process.
    (void)::signal(SIGPIPE, SIG_IGN);

    testHelloResponse();
    testRoundTripWithRealServer();
    testLegacyServerIsRejected();

    if (gFailures != 0) {
        std::fprintf(stderr, "%d ipc check(s) failed\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("ipc: all checks passed\n");
    return EXIT_SUCCESS;
}
