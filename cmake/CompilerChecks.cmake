# Configure-time compiler prerequisites.
#
# C++23 is required (std::expected, std::jthread, std::string::contains).
# Older standard libraries accept the flag but lack the library features, so
# fail early with a clear message instead of a wall of missing-symbol errors.

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND
   CMAKE_CXX_COMPILER_VERSION VERSION_LESS 12)
    message(FATAL_ERROR "popterm requires GCC 12 or newer for C++23")
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" AND
       CMAKE_CXX_COMPILER_VERSION VERSION_LESS 15)
    message(FATAL_ERROR
        "popterm requires AppleClang 15 (Xcode 15) or newer for C++23")
elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND
       CMAKE_CXX_COMPILER_VERSION VERSION_LESS 16)
    message(FATAL_ERROR "popterm requires Clang 16 or newer for C++23")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

# clangd/clang-tidy and editor integrations consume this file. Presets set it
# as a cache variable too; this keeps a plain `cmake -S . -B build` useful.
# CMake pre-creates the cache entry with an empty value, so check for empty
# rather than "not defined"; an explicit -D...=OFF is preserved.
if("${CMAKE_EXPORT_COMPILE_COMMANDS}" STREQUAL "")
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL
        "Generate compile_commands.json for editors and clang tools" FORCE)
endif()
