#include "platform/HttpClient.h"

#include <curl/curl.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "core/HttpUrl.h"
#include "core/UniqueFd.h"

namespace pt {
namespace {

constexpr long kMaxRedirects = 5;

struct CurlDeleter {
    void operator()(CURL* handle) const noexcept {
        if (handle) curl_easy_cleanup(handle);
    }
};

void ensureCurlInitialized() {
    static std::once_flag once;
    std::call_once(once, []() { (void)curl_global_init(CURL_GLOBAL_DEFAULT); });
}

struct GetSink {
    std::string* body = nullptr;
    std::size_t maxBytes = 0;
    bool limitExceeded = false;
};

size_t getWriteCallback(char* data, size_t size, size_t count,
                        void* userdata) {
    auto* sink = static_cast<GetSink*>(userdata);
    if (size != 0 && count > SIZE_MAX / size) return 0;
    const std::size_t bytes = size * count;
    if (bytes > sink->maxBytes - std::min(sink->maxBytes, sink->body->size())) {
        sink->limitExceeded = true;
        return 0;
    }
    sink->body->append(data, bytes);
    return bytes;
}

struct DownloadSink {
    int fd = -1;
    long long maxBytes = 0;
    long long received = 0;
    bool limitExceeded = false;
    bool cancelled = false;
    bool writeFailed = false;
    CURL* curl = nullptr;
    const std::function<bool(long long, long long)>* progress = nullptr;
};

size_t downloadWriteCallback(char* data, size_t size, size_t count,
                             void* userdata) {
    auto* sink = static_cast<DownloadSink*>(userdata);
    if (size != 0 && count > static_cast<size_t>(SIZE_MAX) / size) return 0;
    const std::size_t bytes = size * count;
    if (bytes > static_cast<std::size_t>(sink->maxBytes - sink->received)) {
        sink->limitExceeded = true;
        return 0;
    }
    if (bytes > 0) {
        std::size_t offset = 0;
        while (offset < bytes) {
            const ssize_t written =
                ::write(sink->fd, data + offset, bytes - offset);
            if (written < 0) {
                if (errno == EINTR) continue;
                sink->writeFailed = true;
                return 0;
            }
            if (written == 0) {
                sink->writeFailed = true;
                return 0;
            }
            offset += static_cast<std::size_t>(written);
        }
    }
    sink->received += static_cast<long long>(bytes);
    if (sink->progress && *sink->progress) {
        curl_off_t contentLength = -1;
        long long total = 0;
        if (curl_easy_getinfo(sink->curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,
                              &contentLength) == CURLE_OK &&
            contentLength > 0) {
            total = static_cast<long long>(contentLength);
        }
        if (!(*sink->progress)(sink->received, total)) {
            sink->cancelled = true;
            return 0;
        }
    }
    return bytes;
}

std::string performError(CURLcode result, const char* errorBuffer,
                         bool limitExceeded, bool cancelled, bool writeFailed,
                         bool download) {
    if (cancelled) return "download cancelled";
    if (limitExceeded) return "response exceeds size limit";
    if (writeFailed) {
        return download ? "cannot write download file" : "cannot store response";
    }
    if (errorBuffer && *errorBuffer) return errorBuffer;
    return curl_easy_strerror(result);
}

void configureCommon(CURL* curl, std::string_view url, int timeoutMs,
                     char* errorBuffer) {
    const bool httpsOnly = isHttpsUrl(url);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, kMaxRedirects);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS,
                     static_cast<long>(std::max(timeoutMs, 1)));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS,
                     static_cast<long>(std::min(std::max(timeoutMs, 1), 15000)));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "popterm/" POPTERM_VERSION);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errorBuffer);
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR,
                     httpsOnly ? "https" : "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS,
                     static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS,
                     static_cast<long>(httpsOnly
                                           ? CURLPROTO_HTTPS
                                           : (CURLPROTO_HTTP | CURLPROTO_HTTPS)));
#endif
}

class CurlHttpClient final : public HttpClient {
public:
    Result<std::string> get(std::string_view url, std::size_t maxBytes,
                            int timeoutMs) override {
        ensureCurlInitialized();
        std::unique_ptr<CURL, CurlDeleter> curl(curl_easy_init());
        if (!curl) return fail("cannot initialize HTTP client");

        const std::string urlString(url);
        char errorBuffer[CURL_ERROR_SIZE] = {0};
        configureCommon(curl.get(), url, timeoutMs, errorBuffer);
        curl_easy_setopt(curl.get(), CURLOPT_URL, urlString.c_str());

        std::string body;
        body.reserve(std::min<std::size_t>(maxBytes, 64 * 1024));
        GetSink sink;
        sink.body = &body;
        sink.maxBytes = maxBytes;
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, getWriteCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &sink);

        const CURLcode result = curl_easy_perform(curl.get());
        if (result != CURLE_OK) {
            return fail(performError(result, errorBuffer, sink.limitExceeded,
                                     false, false, false));
        }
        long status = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        if (status < 200 || status >= 300) {
            return fail("HTTP " + std::to_string(status));
        }
        return body;
    }

    Result<void> download(
        std::string_view url, const std::string& destPath, long long maxBytes,
        int timeoutMs,
        std::function<bool(long long, long long)> onProgress) override {
        ensureCurlInitialized();
        std::unique_ptr<CURL, CurlDeleter> curl(curl_easy_init());
        if (!curl) return fail("cannot initialize HTTP client");

        UniqueFd file(::open(destPath.c_str(),
                             O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666));
        if (!file) return fail("cannot open download file: " + destPath);

        auto removePartial = [&]() {
            file.reset();
            std::error_code ec;
            std::filesystem::remove(destPath, ec);
        };

        const std::string urlString(url);
        char errorBuffer[CURL_ERROR_SIZE] = {0};
        configureCommon(curl.get(), url, timeoutMs, errorBuffer);
        curl_easy_setopt(curl.get(), CURLOPT_URL, urlString.c_str());

        DownloadSink sink;
        sink.fd = file.get();
        sink.maxBytes = std::max<long long>(maxBytes, 0);
        sink.curl = curl.get();
        sink.progress = &onProgress;
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION,
                         downloadWriteCallback);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &sink);

        const CURLcode result = curl_easy_perform(curl.get());
        const int closeResult = file.close();
        if (result != CURLE_OK) {
            removePartial();
            return fail(performError(result, errorBuffer, sink.limitExceeded,
                                     sink.cancelled, sink.writeFailed, true));
        }
        long status = 0;
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        if (status < 200 || status >= 300) {
            removePartial();
            return fail("HTTP " + std::to_string(status));
        }
        if (closeResult != 0) {
            removePartial();
            return fail("cannot finish download file: " + destPath);
        }
        return {};
    }
};

}  // namespace

std::unique_ptr<HttpClient> createHttpClient() {
    return std::make_unique<CurlHttpClient>();
}

}  // namespace pt
