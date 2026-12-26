// Linux libcurl transport contract test against a loopback HTTP server.
// No external network is used; HTTPS enforcement lives in the update service
// and is covered by test_update.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#include "platform/HttpClient.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
                         __LINE__, #cond);                              \
            ++gFailures;                                                \
        }                                                               \
    } while (0)

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

bool sendAll(int fd, const char* data, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        const ssize_t n =
            ::send(fd, data + offset, size - offset, MSG_NOSIGNAL);
        if (n <= 0) return false;
        offset += static_cast<std::size_t>(n);
    }
    return true;
}

void sendResponse(int fd, int status, const char* reason,
                  const std::string& contentType, const std::string& body) {
    const std::string header =
        "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n" +
        "Content-Type: " + contentType + "\r\n" +
        "Content-Length: " + std::to_string(body.size()) + "\r\n" +
        "Connection: close\r\n\r\n";
    sendAll(fd, header.data(), header.size());
    sendAll(fd, body.data(), body.size());
}

class LoopbackServer {
public:
    LoopbackServer() {
        ::signal(SIGPIPE, SIG_IGN);
        fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
        if (fd_ < 0) return;
        int one = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) !=
            0) {
            ::close(fd_);
            fd_ = -1;
            return;
        }
        socklen_t len = sizeof(addr);
        if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len) !=
            0) {
            ::close(fd_);
            fd_ = -1;
            return;
        }
        port_ = ntohs(addr.sin_port);
        if (::listen(fd_, 8) != 0) {
            ::close(fd_);
            fd_ = -1;
            return;
        }
        thread_ = std::thread([this]() { serve(); });
    }

    ~LoopbackServer() {
        running_.store(false);
        if (thread_.joinable()) thread_.join();
        if (fd_ >= 0) ::close(fd_);
    }

    LoopbackServer(const LoopbackServer&) = delete;
    LoopbackServer& operator=(const LoopbackServer&) = delete;

    bool ok() const { return fd_ >= 0; }
    int port() const { return port_; }
    std::string url(const std::string& path) const {
        return "http://127.0.0.1:" + std::to_string(port_) + path;
    }

private:
    void serve() {
        while (running_.load()) {
            pollfd pfd{};
            pfd.fd = fd_;
            pfd.events = POLLIN;
            const int ready = ::poll(&pfd, 1, 50);
            if (ready <= 0) continue;
            const int client = ::accept(fd_, nullptr, nullptr);
            if (client < 0) continue;
            handle(client);
            ::close(client);
        }
    }

    static std::string requestPath(int fd) {
        std::string request;
        char buffer[2048];
        while (request.find("\r\n\r\n") == std::string::npos &&
               request.size() < 16384) {
            const ssize_t n = ::recv(fd, buffer, sizeof(buffer), 0);
            if (n <= 0) break;
            request.append(buffer, static_cast<std::size_t>(n));
        }
        const std::size_t firstSpace = request.find(' ');
        if (firstSpace == std::string::npos) return {};
        const std::size_t secondSpace = request.find(' ', firstSpace + 1);
        if (secondSpace == std::string::npos) return {};
        return request.substr(firstSpace + 1, secondSpace - firstSpace - 1);
    }

    void handle(int client) {
        const std::string path = requestPath(client);
        if (path == "/ok") {
            sendResponse(client, 200, "OK", "text/plain", "hello world");
            return;
        }
        if (path == "/redirect") {
            const std::string header =
                "HTTP/1.1 302 Found\r\nLocation: /ok\r\n"
                "Content-Length: 0\r\nConnection: close\r\n\r\n";
            sendAll(client, header.data(), header.size());
            return;
        }
        if (path == "/error") {
            sendResponse(client, 500, "Internal Server Error", "text/plain",
                         "nope");
            return;
        }
        if (path == "/big") {
            sendResponse(client, 200, "OK", "application/octet-stream",
                         std::string(64, 'x'));
            return;
        }
        if (path == "/download") {
            std::string body;
            body.reserve(4096);
            for (int i = 0; i < 4096; ++i) {
                body.push_back(static_cast<char>('a' + (i % 26)));
            }
            const std::string header =
                "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n"
                "Content-Length: 4096\r\nConnection: close\r\n\r\n";
            if (!sendAll(client, header.data(), header.size())) return;
            for (std::size_t offset = 0; offset < body.size(); offset += 512) {
                const std::size_t chunk =
                    std::min<std::size_t>(512, body.size() - offset);
                if (!sendAll(client, body.data() + offset, chunk)) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            return;
        }
        sendResponse(client, 404, "Not Found", "text/plain", "missing");
    }

    int fd_ = -1;
    int port_ = 0;
    std::atomic<bool> running_{true};
    std::thread thread_;
};

void testGet(const LoopbackServer& server, HttpClient& http) {
    auto ok = http.get(server.url("/ok"), 1024, 5000);
    CHECK(ok.has_value());
    if (ok) CHECK(*ok == "hello world");

    auto redirect = http.get(server.url("/redirect"), 1024, 5000);
    CHECK(redirect.has_value());
    if (redirect) CHECK(*redirect == "hello world");

    auto limited = http.get(server.url("/big"), 10, 5000);
    CHECK(!limited.has_value());
    if (!limited) CHECK(contains(limited.error().message, "size limit"));

    auto failed = http.get(server.url("/error"), 1024, 5000);
    CHECK(!failed.has_value());
    if (failed) CHECK(contains(failed.error().message, "HTTP 500"));

    // A port that was bound and immediately closed refuses connections.
    int probe = ::socket(AF_INET, SOCK_STREAM, 0);
    CHECK(probe >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    ::bind(probe, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    socklen_t len = sizeof(addr);
    ::getsockname(probe, reinterpret_cast<sockaddr*>(&addr), &len);
    const int closedPort = ntohs(addr.sin_port);
    ::close(probe);
    auto refused = http.get(
        "http://127.0.0.1:" + std::to_string(closedPort) + "/x", 1024, 2000);
    CHECK(!refused.has_value());
}

void testDownload(const LoopbackServer& server, HttpClient& http) {
    const std::string path =
        "/tmp/popterm-http-download-" + std::to_string(::getpid()) + ".bin";
    std::error_code ec;
    std::filesystem::remove(path, ec);

    std::vector<long long> received;
    auto ok = http.download(
        server.url("/download"), path, 8192, 5000,
        [&](long long done, long long total) {
            CHECK(total == 4096);
            received.push_back(done);
            return true;
        });
    CHECK(ok.has_value());
    if (ok) {
        CHECK(!received.empty());
        CHECK(received.back() == 4096);
        std::ifstream in(path, std::ios::binary);
        std::string data((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        CHECK(data.size() == 4096);
        if (!data.empty()) CHECK(data.front() == 'a');
        CHECK(data.find('z') != std::string::npos);
    }
    std::filesystem::remove(path, ec);

    auto cancelled = http.download(
        server.url("/download"), path, 8192, 5000,
        [](long long done, long long) { return done == 0; });
    CHECK(!cancelled.has_value());
    if (!cancelled) CHECK(contains(cancelled.error().message, "cancelled"));
    CHECK(!std::filesystem::exists(path));

    auto limited = http.download(
        server.url("/big"), path, 10, 5000,
        [](long long, long long) { return true; });
    CHECK(!limited.has_value());
    if (!limited) CHECK(contains(limited.error().message, "size limit"));
    CHECK(!std::filesystem::exists(path));
}

}  // namespace

int main() {
    LoopbackServer server;
    if (!server.ok()) {
        std::fprintf(stderr, "cannot start loopback HTTP server\n");
        return 1;
    }
    auto http = createHttpClient();
    CHECK(http != nullptr);
    if (http) {
        testGet(server, *http);
        testDownload(server, *http);
    }
    if (gFailures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("http tests passed\n");
    return 0;
}
