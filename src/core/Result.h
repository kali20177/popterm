// Explicit fallible results.
//
// The old API style was `bool f(..., std::string* err)`: easy to ignore, easy
// to forget, and it forces every caller to declare an error string even when
// it only wants to log. `Result<T>` makes failure part of the type and keeps
// the message attached to the failure.
#pragma once

#include <expected>
#include <string>
#include <utility>

namespace pt {

struct Error {
    std::string message;
    int code = 0;  // errno / posix_spawn rc / domain code, 0 when unknown
};

template <class T>
using Result = std::expected<T, Error>;

inline std::unexpected<Error> fail(std::string message, int code = 0) {
    return std::unexpected(Error{std::move(message), code});
}

}  // namespace pt
