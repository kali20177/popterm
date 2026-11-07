# Options shared by every first-party target.
#
# Vendored targets (libvterm, ImGui) deliberately do not link popterm_flags:
# they keep their own language standard and warning policy. Sanitizers are the
# exception and are applied globally, so vendored C code is instrumented too.

set(POPTERM_SANITIZE "" CACHE STRING
    "Sanitizer list for all targets (e.g. address,undefined; empty disables)")

if(POPTERM_SANITIZE)
    add_compile_options(
        -fsanitize=${POPTERM_SANITIZE}
        -fno-omit-frame-pointer
        -fno-sanitize-recover=all)
    add_link_options(-fsanitize=${POPTERM_SANITIZE})
endif()

find_package(Threads REQUIRED)

add_library(popterm_flags INTERFACE)
add_library(popterm::flags ALIAS popterm_flags)

# First-party headers are included as "core/...", "render/...", etc. A single
# include root is an intentional project convention; module boundaries are
# enforced by the link graph and by source ownership, not by sandboxing
# include directories.
target_include_directories(popterm_flags INTERFACE ${PROJECT_SOURCE_DIR}/src)

# One definition for the application and every test that links a module.
target_compile_definitions(popterm_flags INTERFACE
    POPTERM_VERSION="${PROJECT_VERSION}")

if(CMAKE_CXX_COMPILER_ID MATCHES "AppleClang|Clang|GNU")
    target_compile_options(popterm_flags INTERFACE
        -Wall -Wextra -Wno-unused-parameter)
endif()

target_link_libraries(popterm_flags INTERFACE Threads::Threads)
