// Self-contained SHA-256 (FIPS 180-4) for downloaded update verification.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace pt {

class Sha256 {
public:
    Sha256();

    void update(const std::uint8_t* data, std::size_t size);
    void update(std::string_view data);

    // Finalizes and returns the 32-byte digest. The object must not be used
    // for further updates afterwards.
    std::array<std::uint8_t, 32> finish();

    // Convenience: lowercase 64-character hex digest.
    std::string finishHex();

private:
    void transform(const std::uint8_t* block);

    std::uint32_t state_[8];
    std::uint64_t bitLength_ = 0;
    std::uint8_t buffer_[64];
    std::size_t bufferSize_ = 0;
};

std::string sha256Hex(std::string_view data);

}  // namespace pt
