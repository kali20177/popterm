cmake_minimum_required(VERSION 3.24)
project(popterm VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)

# C++23 is required (std::string::contains is used). Older standard libraries
# accept the flag but lack the library features, so fail early with a clear
# message instead of a wall of missing-symbol errors.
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

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

if(APPLE)
    enable_language(OBJCXX)
endif()

find_package(PkgConfig REQUIRED)
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
pkg_check_modules(FREETYPE REQUIRED IMPORTED_TARGET freetype2)
# HarfBuzz is intentionally not linked yet: v1 renders grapheme clusters with
# FreeType only. Add it when complex-script shaping lands.

# ---------------------------------------------------------------------------
# vendored libvterm (parser + state + reference screen)
# ---------------------------------------------------------------------------
set(VTERM_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libvterm)
file(GLOB VTERM_SOURCES ${VTERM_DIR}/src/*.c)
add_library(vterm STATIC ${VTERM_SOURCES})
target_include_directories(vterm
    PUBLIC ${VTERM_DIR}/include
    PRIVATE ${VTERM_DIR}/src)
target_compile_definitions(vterm PRIVATE _XOPEN_SOURCE=700 _DEFAULT_SOURCE)
target_compile_options(vterm PRIVATE -w)

# ---------------------------------------------------------------------------
# Dear ImGui (settings UI only; created lazily on first open at runtime)
# ---------------------------------------------------------------------------
include(FetchContent)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://gitee.com/kali_mufasa/imgui.git
    GIT_TAG v1.93.0
    GIT_SHALLOW TRUE
    GIT_PROGRESS TRUE
)
FetchContent_MakeAvailable(imgui)

add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp
)
target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends)
target_link_libraries(imgui PUBLIC PkgConfig::SDL3)
target_compile_options(imgui PRIVATE -w)

# ---------------------------------------------------------------------------
# popterm
# ---------------------------------------------------------------------------
set(POPTERM_SOURCES
    src/main.cpp
    src/core/Log.cpp
    src/core/Theme.cpp
    src/core/ThemeIO.cpp
    src/core/Locale.cpp
    src/core/Hotkey.cpp
    src/core/GridGeometry.cpp
    src/term/VTermEngine.cpp
    src/term/Pty.cpp
    src/term/ChildReaper.cpp
    src/term/IoThread.cpp
    src/render/Renderer.cpp
    src/render/GlyphAtlas.cpp
    src/render/FontProviderFreeType.cpp
    src/app/App.cpp
    src/app/Config.cpp
    src/app/TerminalSession.cpp
    src/app/WindowController.cpp
    src/app/SingleInstance.cpp
    src/ui/SettingsWindow.cpp
    src/ui/TabBar.cpp
)

if(APPLE)
    list(APPEND POPTERM_SOURCES src/platform/macos/MacPlatform.mm)
elseif(UNIX)
    list(APPEND POPTERM_SOURCES src/platform/linux/LinuxPlatform.cpp)
endif()

add_executable(popterm ${POPTERM_SOURCES})

target_include_directories(popterm PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm PRIVATE vterm imgui PkgConfig::SDL3 PkgConfig::FREETYPE)

target_compile_options(popterm PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_compile_definitions(popterm PRIVATE
    POPTERM_VERSION="${PROJECT_VERSION}")

if(APPLE)
    target_link_libraries(popterm PRIVATE
        "-framework Cocoa"
        "-framework Carbon"
        "-framework CoreFoundation")
    set_target_properties(popterm PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_INFO_PLIST
            ${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in
        MACOSX_BUNDLE_BUNDLE_NAME "popterm"
        MACOSX_BUNDLE_GUI_IDENTIFIER "dev.popterm"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}")
elseif(UNIX)
    # The Linux platform layer grabs hotkeys through its own Xlib connection.
    find_package(X11)
    if(X11_FOUND)
        target_link_libraries(popterm PRIVATE X11::X11)
    else()
        message(WARNING "X11 not found: global hotkeys will be unavailable")
    endif()
endif()

if(HARFBUZZ_FOUND AND POPTERM_WITH_HARFBUZZ)
    target_link_libraries(popterm PRIVATE PkgConfig::HARFBUZZ)
    target_compile_definitions(popterm PRIVATE POPTERM_HAVE_HARFBUZZ=1)
endif()

# ---------------------------------------------------------------------------
# tests (header-only math + small core pieces)
# ---------------------------------------------------------------------------
enable_testing()
add_executable(popterm_tests tests/test_main.cpp)
target_include_directories(popterm_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_tests COMMAND popterm_tests)

# Terminal-core tests drive the real libvterm-backed engine.
add_executable(popterm_term_tests
    tests/test_term.cpp
    src/term/VTermEngine.cpp
)
target_include_directories(popterm_term_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_term_tests PRIVATE vterm PkgConfig::SDL3)
target_compile_options(popterm_term_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_term_tests COMMAND popterm_term_tests)

# Font fallback / rasterisation tests (no SDL needed).
add_executable(popterm_font_tests
    tests/test_font.cpp
    src/render/FontProviderFreeType.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_font_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_font_tests PRIVATE PkgConfig::FREETYPE)
target_compile_options(popterm_font_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_font_tests COMMAND popterm_font_tests)

# Hotkey / keybinding parsing + matching.
add_executable(popterm_hotkey_tests
    tests/test_hotkey.cpp
    src/core/Hotkey.cpp
)
target_include_directories(popterm_hotkey_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_hotkey_tests PRIVATE PkgConfig::SDL3)
target_compile_options(popterm_hotkey_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_hotkey_tests COMMAND popterm_hotkey_tests)

# Config diff + in-place patch (settings UI persistence).
add_executable(popterm_config_tests
    tests/test_config.cpp
    src/app/Config.cpp
    src/core/Theme.cpp
    src/core/ThemeIO.cpp
    src/core/Locale.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_config_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_config_tests PRIVATE -Wall -Wextra)
if(APPLE)
    target_link_libraries(popterm_config_tests PRIVATE
        "-framework CoreFoundation")
endif()
add_test(NAME popterm_config_tests COMMAND popterm_config_tests)

# UI language resolution: explicit spellings, POSIX precedence, macOS prefs.
add_executable(popterm_locale_tests
    tests/test_locale.cpp
    src/core/Locale.cpp
)
target_include_directories(popterm_locale_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_locale_tests PRIVATE -Wall -Wextra)
if(APPLE)
    target_link_libraries(popterm_locale_tests PRIVATE
        "-framework CoreFoundation")
endif()
add_test(NAME popterm_locale_tests COMMAND popterm_locale_tests)

# Tab strip layout: widths, overflow and hit-testing.
add_executable(popterm_tabbar_tests
    tests/test_tabbar.cpp
    src/ui/TabBar.cpp
)
target_include_directories(popterm_tabbar_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_tabbar_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_tabbar_tests COMMAND popterm_tabbar_tests)

# PTY spawn/terminate: controlling terminal, exit status, non-blocking
# teardown and child reaping.
add_executable(popterm_pty_tests
    tests/test_pty.cpp
    src/term/Pty.cpp
    src/term/ChildReaper.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_pty_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_pty_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_pty_tests COMMAND popterm_pty_tests)

# TerminalSession: PTY + engine + IoThread aggregate and ordered teardown.
add_executable(popterm_session_tests
    tests/test_session.cpp
    src/app/TerminalSession.cpp
    src/term/Pty.cpp
    src/term/ChildReaper.cpp
    src/term/IoThread.cpp
    src/term/VTermEngine.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_session_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_session_tests PRIVATE vterm PkgConfig::SDL3)
target_compile_options(popterm_session_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_session_tests COMMAND popterm_session_tests)

# SingleInstance IPC: hello handshake, protocol negotiation, legacy rejection.
add_executable(popterm_ipc_tests
    tests/test_ipc.cpp
    src/app/SingleInstance.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_ipc_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_ipc_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_ipc_tests COMMAND popterm_ipc_tests)

# A binary that deliberately omits the helper dispatch: the recursion guard
# must turn that into one clear spawn failure instead of a process bomb.
add_executable(popterm_pty_nodispatch
    tests/pty_nodispatch.cpp
    src/term/Pty.cpp
    src/term/ChildReaper.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_pty_nodispatch
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_pty_nodispatch PRIVATE -Wall -Wextra)
add_test(NAME popterm_pty_nodispatch COMMAND popterm_pty_nodispatch)

# IoThread: dup ownership and add/remove delivery isolation (no SDL).
add_executable(popterm_io_tests
    tests/test_io.cpp
    src/term/IoThread.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_io_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_io_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_io_tests COMMAND popterm_io_tests)

# Theme presets and theme-file import (Alacritty / Windows Terminal / iTerm2).
add_executable(popterm_theme_tests
    tests/test_theme.cpp
    src/core/Theme.cpp
    src/core/ThemeIO.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_theme_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_theme_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_theme_tests COMMAND popterm_theme_tests)

# Grid layout arithmetic: cell fitting, content size, hit-test clamping.
add_executable(popterm_grid_tests
    tests/test_grid.cpp
    src/core/GridGeometry.cpp
)
target_include_directories(popterm_grid_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_grid_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_grid_tests COMMAND popterm_grid_tests)

# CLI usage errors for --import-theme / --scheme (exit codes, no startup).
add_test(NAME popterm_cli_tests
    COMMAND ${CMAKE_COMMAND}
        -DPOPTERM=$<TARGET_FILE:popterm>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli.cmake)

# PTY spawn/teardown timings (not a pass/fail test).
add_executable(popterm_bench_pty
    tests/bench_pty.cpp
    src/term/Pty.cpp
    src/term/ChildReaper.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_bench_pty
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_bench_pty PRIVATE -Wall -Wextra)
