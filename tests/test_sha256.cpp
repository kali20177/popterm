// SHA-256 standard vectors and streaming consistency.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "core/Sha256.h"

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

void testVectors() {
    CHECK(sha256Hex("") ==
          "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256Hex("abc") ==
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    std::string million(1000000, 'a');
    CHECK(sha256Hex(million) ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    Sha256 streaming;
    for (std::size_t offset = 0; offset < million.size(); offset += 37) {
        const std::size_t chunk =
            std::min<std::size_t>(37, million.size() - offset);
        streaming.update(std::string_view(million).substr(offset, chunk));
    }
    CHECK(streaming.finishHex() ==
          "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    // Multi-block messages around the 55/56/64-byte padding boundaries agree
    // between one-shot and chunked updates.
    for (const std::size_t size : {55u, 56u, 63u, 64u, 65u, 128u}) {
        const std::string data(size, 'x');
        Sha256 chunked;
        for (std::size_t i = 0; i < data.size(); i += 7) {
            chunked.update(std::string_view(data).substr(i, 7));
        }
        CHECK(sha256Hex(data) == chunked.finishHex());
    }
}

}  // namespace

int main() {
    testVectors();
    if (gFailures != 0) {
        std::fprintf(stderr, "%d failure(s)\n", gFailures);
        return 1;
    }
    std::printf("sha256 tests passed\n");
    return 0;
}
