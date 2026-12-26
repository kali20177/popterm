// Base64 helpers shared by the kitty graphics decoder and persisted update
// state. Encoding emits standard padded base64; decoding is strict and expects
// a multiple of four characters with canonical padding.
#pragma once

#include <string>
#include <string_view>

#include "core/Result.h"

namespace pt {

// Returns 0..63 for a base64 digit, or -1 for any other byte.
int base64Value(unsigned char c);

std::string base64Encode(std::string_view input);

Result<std::string> base64Decode(std::string_view input);

}  // namespace pt
