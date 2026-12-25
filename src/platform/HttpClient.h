// Minimal HTTP(S) client seam for the update check.
//
// The transport follows redirects (staying on the initial scheme), verifies
// TLS, never sends credentials or cookies, and enforces a response size cap.
// Callers validate that the initial URL is https://; the transport itself
// accepts http:// as well so a loopback contract test can exercise it without
// TLS. Methods block the calling thread and are meant to run on a worker.
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "core/Result.h"

namespace pt {

class HttpClient {
public:
    virtual ~HttpClient() = default;

    // Fetches a small document. Fails when the response is not 2xx, exceeds
    // `maxBytes`, times out, or cannot connect.
    virtual Result<std::string> get(std::string_view url, std::size_t maxBytes,
                                    int timeoutMs) = 0;

    // Downloads to `destPath`. `maxBytes` caps the body; exceeding it aborts
    // and removes the file. `onProgress` receives (received, total) where
    // total is the Content-Length when known, otherwise 0; returning false
    // cancels the transfer. A failed or cancelled download removes the
    // destination file. Parent directories must already exist.
    virtual Result<void> download(
        std::string_view url, const std::string& destPath, long long maxBytes,
        int timeoutMs,
        std::function<bool(long long received, long long total)> onProgress) = 0;
};

// Production client: libcurl on Linux, NSURLSession on macOS.
std::unique_ptr<HttpClient> createHttpClient();

}  // namespace pt
