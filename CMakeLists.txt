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

# ---------------------------------------------------------------------------
# system dependencies (floors mirror README.md / docs/dependencies.md)
# ---------------------------------------------------------------------------
find_package(PkgConfig REQUIRED)

# pkg_check_modules' REQUIRED failure is one terse line and says nothing about
# how to fix it, so probe QUIETly and print the requirement plus an install
# hint. This is a macro, not a function, so the <prefix>_* variables (notably
# FREETYPE_INCLUDE_DIRS) stay in this scope for the header check below.
macro(popterm_require_pkg prefix module spec hint)
    pkg_check_modules(${prefix} QUIET IMPORTED_TARGET "${spec}")
    if(NOT ${prefix}_FOUND)
        execute_process(
            COMMAND ${PKG_CONFIG_EXECUTABLE} --modversion ${module}
            RESULT_VARIABLE _popterm_pkg_result
            OUTPUT_VARIABLE _popterm_pkg_installed
            ERROR_QUIET
            OUTPUT_STRIP_TRAILING_WHITESPACE)
        if(_popterm_pkg_result EQUAL 0 AND _popterm_pkg_installed)
            set(_popterm_pkg_state
                "detected ${_popterm_pkg_installed}, need ${spec}")
        else()
            set(_popterm_pkg_state "not found")
        endif()
        message(FATAL_ERROR
            "popterm requires pkg-config module '${module}' "
            "(${_popterm_pkg_state}).\n${hint}")
    endif()
endmacro()

popterm_require_pkg(SDL3 sdl3 "sdl3>=3.4" [=[
Install SDL3 3.4 or newer:
  macOS:         brew install sdl3
  Debian/Ubuntu: SDL3 3.4 is not packaged in Debian 12 / Ubuntu 22.04; build
                 it from source (https://github.com/libsdl-org/SDL) so that
                 `pkg-config --modversion sdl3` reports at least 3.4.
]=])

popterm_require_pkg(FREETYPE freetype2 "freetype2>=2.5.0" [=[
Install FreeType 2.5.0 or newer:
  macOS:         brew install freetype
  Debian/Ubuntu: sudo apt install libfreetype-dev
]=])

# FreeType's pkg-config `Version` field is the libtool version on upstream
# builds (Homebrew reports 26.7.20 for FreeType 2.15.0), so the constraint
# above alone cannot reject a 2.4 release. Check the release macros from the
# header we actually compile against. 2.5.0 is the first release with
# FT_LOAD_COLOR and FT_PIXEL_MODE_BGRA, the two version-gated APIs used by
# FontProviderFreeType.cpp (it does not use FT_Palette_*).
set(_popterm_ft_header "")
foreach(_dir ${FREETYPE_INCLUDE_DIRS})
    if(EXISTS "${_dir}/freetype/freetype.h")
        set(_popterm_ft_header "${_dir}/freetype/freetype.h")
        break()
    endif()
endforeach()
if(NOT _popterm_ft_header)
    message(FATAL_ERROR
        "cannot find freetype/freetype.h in FREETYPE_INCLUDE_DIRS "
        "(${FREETYPE_INCLUDE_DIRS})")
endif()
foreach(_part MAJOR MINOR PATCH)
    file(STRINGS "${_popterm_ft_header}" _popterm_ft_${_part}
         REGEX "^#define[ \t]+FREETYPE_${_part}[ \t]+[0-9]+")
    if(NOT _popterm_ft_${_part})
        message(FATAL_ERROR
            "cannot parse FREETYPE_${_part} from ${_popterm_ft_header}")
    endif()
    string(REGEX MATCH "[0-9]+$" _popterm_ft_${_part}
           "${_popterm_ft_${_part}}")
endforeach()
set(_popterm_ft_release
    "${_popterm_ft_MAJOR}.${_popterm_ft_MINOR}.${_popterm_ft_PATCH}")
if(_popterm_ft_release VERSION_LESS 2.5.0)
    message(FATAL_ERROR
        "popterm requires FreeType 2.5.0 or newer (FT_LOAD_COLOR and "
        "FT_PIXEL_MODE_BGRA); found ${_popterm_ft_release}.")
endif()

# HarfBuzz is optional: when present, one grapheme cluster (a base codepoint
# plus its combining marks / ZWJ parts) is shaped as a unit; without it the
# renderer layers the codepoints with FreeType alone. Detection is never fatal
# and -DPOPTERM_WITH_HARFBUZZ=OFF is the supported way to build the fallback
# path. 2.6.0 is the first release with hb_ft_font_create_referenced(), which
# the shaping path needs to share the FreeType faces.
option(POPTERM_WITH_HARFBUZZ
    "Shape grapheme clusters with HarfBuzz when it is installed" ON)
set(POPTERM_HARFBUZZ_ENABLED FALSE)
if(POPTERM_WITH_HARFBUZZ)
    pkg_check_modules(HARFBUZZ QUIET IMPORTED_TARGET "harfbuzz>=2.6")
    if(HARFBUZZ_FOUND)
        set(POPTERM_HARFBUZZ_ENABLED TRUE)
    endif()
endif()
if(POPTERM_HARFBUZZ_ENABLED)
    message(STATUS
        "popterm: harfbuzz ${HARFBUZZ_VERSION} found -> grapheme clusters are "
        "shaped (HarfBuzz)")
elseif(POPTERM_WITH_HARFBUZZ)
    message(STATUS
        "popterm: harfbuzz not found -> grapheme clusters use the FreeType "
        "layering fallback")
else()
    message(STATUS
        "popterm: harfbuzz disabled by POPTERM_WITH_HARFBUZZ=OFF -> grapheme "
        "clusters use the FreeType layering fallback")
endif()

# ---------------------------------------------------------------------------
# vendored libvterm (parser + state + reference screen)
# ---------------------------------------------------------------------------
set(VTERM_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libvterm)
# The engine is written against the libvterm 0.3 API; a minor bump changes the
# callback/state layout. Fail at configure time with the vendored version
# instead of a wall of C compiler errors.
set(_popterm_vterm_header ${VTERM_DIR}/include/vterm.h)
foreach(_part MAJOR MINOR PATCH)
    file(STRINGS "${_popterm_vterm_header}" _popterm_vterm_${_part}
         REGEX "^#define[ \t]+VTERM_VERSION_${_part}[ \t]+[0-9]+")
    if(NOT _popterm_vterm_${_part})
        message(FATAL_ERROR
            "cannot parse VTERM_VERSION_${_part} from "
            "${_popterm_vterm_header}")
    endif()
    string(REGEX MATCH "[0-9]+$" _popterm_vterm_${_part}
           "${_popterm_vterm_${_part}}")
endforeach()
set(_popterm_vterm_version
    "${_popterm_vterm_MAJOR}.${_popterm_vterm_MINOR}.${_popterm_vterm_PATCH}")
if(NOT _popterm_vterm_MAJOR EQUAL 0 OR NOT _popterm_vterm_MINOR EQUAL 3)
    message(FATAL_ERROR
        "vendored libvterm must be 0.3.x (third_party/libvterm); found "
        "${_popterm_vterm_version}. Update the vendored tree and "
        "docs/dependencies.md together.")
endif()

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

# The tag pins v1.93.0, but -DFETCHCONTENT_SOURCE_DIR_IMGUI=... bypasses the
# tag entirely. Verify the header we actually compile so an older checkout or
# a moved tag fails here instead of with backend API errors.
set(_popterm_imgui_header ${imgui_SOURCE_DIR}/imgui.h)
file(STRINGS "${_popterm_imgui_header}" _popterm_imgui_version_line
     REGEX "^#define[ \t]+IMGUI_VERSION[ \t]+\"")
file(STRINGS "${_popterm_imgui_header}" _popterm_imgui_num_line
     REGEX "^#define[ \t]+IMGUI_VERSION_NUM[ \t]+[0-9]+")
if(NOT _popterm_imgui_num_line)
    message(FATAL_ERROR
        "cannot parse IMGUI_VERSION_NUM from ${_popterm_imgui_header}")
endif()
string(REGEX MATCH "[0-9]+$" _popterm_imgui_num "${_popterm_imgui_num_line}")
if(_popterm_imgui_num LESS 19300)
    string(REGEX REPLACE "^.*\"([^\"]+)\".*$" "\\1" _popterm_imgui_version
           "${_popterm_imgui_version_line}")
    message(FATAL_ERROR
        "popterm requires Dear ImGui 1.93.0 or newer "
        "(IMGUI_VERSION_NUM >= 19300); ${imgui_SOURCE_DIR} reports "
        "${_popterm_imgui_version} (IMGUI_VERSION_NUM "
        "${_popterm_imgui_num}). Check the GIT_TAG or "
        "FETCHCONTENT_SOURCE_DIR_IMGUI.")
endif()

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
    src/core/Bench.cpp
    src/core/Log.cpp
    src/core/Theme.cpp
    src/core/ThemeIO.cpp
    src/core/Locale.cpp
    src/core/Hotkey.cpp
    src/core/GridGeometry.cpp
    src/core/Scrollbar.cpp
    src/core/TabBarLayout.cpp
    src/core/UrlDetect.cpp
    src/core/Toml.cpp
    src/term/VTermEngine.cpp
    src/term/Graphics.cpp
    src/term/Pty.cpp
    src/term/WriteQueue.cpp
    src/term/ChildReaper.cpp
    src/term/IoThread.cpp
    src/render/Painter.cpp
    src/render/PaintMath.cpp
    src/render/TextPainter.cpp
    src/render/GridPainter.cpp
    src/render/TabBarPainter.cpp
    src/render/MenuPainter.cpp
    src/render/SearchPainter.cpp
    src/render/ScrollbarPainter.cpp
    src/render/ImagePainter.cpp
    src/render/Renderer.cpp
    src/render/GlyphAtlas.cpp
    src/render/FontProviderFreeType.cpp
    src/app/App.cpp
    src/app/ConfigSchema.cpp
    src/app/Config.cpp
    src/app/ThemeSelection.cpp
    src/app/InputRouter.cpp
    src/app/PresentationController.cpp
    src/app/TerminalSession.cpp
    src/app/WindowController.cpp
    src/app/SingleInstance.cpp
    src/ui/SettingsWindow.cpp
    # Wayland startup decision + POPTERM_XWAYLAND hint (no-op off Linux).
    src/platform/PlatformStartup.cpp
)

if(APPLE)
    list(APPEND POPTERM_SOURCES
        src/platform/macos/MacPlatform.mm
        src/platform/macos/MacTray.mm)
elseif(UNIX)
    list(APPEND POPTERM_SOURCES
        src/platform/linux/LinuxPlatform.cpp
        src/platform/linux/LinuxTray.cpp)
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

    # Optional tray dependency: the StatusNotifierItem backend in
    # LinuxTray.cpp needs libdbus-1. Detection is never fatal - without it the
    # file compiles to a documented no-op and capabilities().tray stays false,
    # so a plain build (or a system without D-Bus development headers) keeps
    # working.
    pkg_check_modules(DBUS QUIET IMPORTED_TARGET dbus-1)
    if(DBUS_FOUND)
        target_link_libraries(popterm PRIVATE PkgConfig::DBUS)
        target_compile_definitions(popterm PRIVATE POPTERM_HAVE_DBUS=1)
        message(STATUS
            "popterm: dbus-1 ${DBUS_VERSION} found -> Linux tray "
            "(StatusNotifierItem) enabled")
    else()
        message(STATUS
            "popterm: dbus-1 not found -> Linux tray disabled "
            "(hotkey/IPC still work; install libdbus-1-dev to enable it)")
    endif()
endif()

if(POPTERM_HARFBUZZ_ENABLED)
    target_link_libraries(popterm PRIVATE PkgConfig::HARFBUZZ)
    target_compile_definitions(popterm PRIVATE POPTERM_HAVE_HARFBUZZ=1)
endif()

# ---------------------------------------------------------------------------
# install rules
# ---------------------------------------------------------------------------
# `cmake --install build --prefix <dir>` stages popterm.app on macOS (bundle at
# the prefix root) and bin/popterm on Linux. The release packaging scripts
# assemble their own trees, but these rules keep a plain install working.
install(TARGETS popterm
    BUNDLE DESTINATION .
    RUNTIME DESTINATION bin)

if(UNIX AND NOT APPLE)
    # Desktop entry for hotkey bindings plus a systemd user unit that starts
    # the resident instance at graphical login. Documentation/examples make a
    # .deb assembled from this tree self-describing.
    install(FILES packaging/linux/popterm.desktop
        DESTINATION share/applications)
    install(FILES packaging/linux/popterm.service
        DESTINATION lib/systemd/user)
    install(FILES README.md
        DESTINATION share/doc/popterm)
    install(FILES examples/config.toml
        DESTINATION share/doc/popterm/examples)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
        install(FILES LICENSE DESTINATION share/doc/popterm)
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/popterm.png")
        install(FILES packaging/linux/popterm.png
            DESTINATION share/icons/hicolor/256x256/apps
            RENAME popterm.png)
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/popterm.svg")
        install(FILES packaging/linux/popterm.svg
            DESTINATION share/icons/hicolor/scalable/apps
            RENAME popterm.svg)
    endif()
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
    src/term/Graphics.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_term_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_term_tests PRIVATE vterm PkgConfig::SDL3)
target_compile_options(popterm_term_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_term_tests COMMAND popterm_term_tests)

# Kitty/sixel decoding: the SDL-free graphics core (base64, kitty control
# keys, chunking, sixel raster/palette/repeat, placement math and caps).
add_executable(popterm_graphics_tests
    tests/test_graphics.cpp
    src/term/Graphics.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_graphics_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_graphics_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_graphics_tests COMMAND popterm_graphics_tests)

# ImagePainter smoke test: a kitty image reaches a real SDL texture under the
# dummy video driver. Skips cleanly when the driver or a renderer is missing.
add_executable(popterm_image_tests
    tests/test_image.cpp
    src/render/ImagePainter.cpp
    src/core/GridGeometry.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_image_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_image_tests PRIVATE PkgConfig::SDL3)
target_compile_options(popterm_image_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_image_tests COMMAND popterm_image_tests)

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

# Grapheme cluster shaping: HarfBuzz when available, FreeType layering
# otherwise. Links the same provider the renderer uses, so the test exercises
# the real face selection and the compiled-in path.
add_executable(popterm_shaping_tests
    tests/test_shaping.cpp
    src/render/FontProviderFreeType.cpp
    src/render/PaintMath.cpp
    src/core/TabBarLayout.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_shaping_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_shaping_tests PRIVATE PkgConfig::FREETYPE)
target_compile_options(popterm_shaping_tests PRIVATE -Wall -Wextra)
if(POPTERM_HARFBUZZ_ENABLED)
    target_link_libraries(popterm_shaping_tests PRIVATE PkgConfig::HARFBUZZ)
    target_compile_definitions(popterm_shaping_tests PRIVATE
        POPTERM_HAVE_HARFBUZZ=1)
endif()
add_test(NAME popterm_shaping_tests COMMAND popterm_shaping_tests)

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
    src/app/ConfigSchema.cpp
    src/core/Theme.cpp
    src/core/ThemeIO.cpp
    src/core/Locale.cpp
    src/core/Log.cpp
    src/core/Toml.cpp
)
target_include_directories(popterm_config_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_config_tests PRIVATE -Wall -Wextra)
if(APPLE)
    target_link_libraries(popterm_config_tests PRIVATE
        "-framework CoreFoundation")
endif()
add_test(NAME popterm_config_tests COMMAND popterm_config_tests)

# Config schema: descriptor round-trips, defaults, invalid values, completeness
# and the shared TOML scanner.
add_executable(popterm_schema_tests
    tests/test_schema.cpp
    src/app/Config.cpp
    src/app/ConfigSchema.cpp
    src/core/Theme.cpp
    src/core/ThemeIO.cpp
    src/core/Locale.cpp
    src/core/Log.cpp
    src/core/Toml.cpp
)
target_include_directories(popterm_schema_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_schema_tests PRIVATE -Wall -Wextra)
if(APPLE)
    target_link_libraries(popterm_schema_tests PRIVATE
        "-framework CoreFoundation")
endif()
add_test(NAME popterm_schema_tests COMMAND popterm_schema_tests)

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
    src/core/TabBarLayout.cpp
)
target_include_directories(popterm_tabbar_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_tabbar_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_tabbar_tests COMMAND popterm_tabbar_tests)

# Painter arithmetic: label truncation boundaries and menu-row clipping.
# Pure code only (no SDL, no window).
add_executable(popterm_painter_tests
    tests/test_painters.cpp
    src/render/PaintMath.cpp
    src/core/GridGeometry.cpp
    src/core/TabBarLayout.cpp
)
target_include_directories(popterm_painter_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_painter_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_painter_tests COMMAND popterm_painter_tests)

# URL detection: scheme recognition, punctuation trimming and display-column
# mapping. Pure code only (no SDL, no window).
add_executable(popterm_url_tests
    tests/test_url.cpp
    src/core/UrlDetect.cpp
)
target_include_directories(popterm_url_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_url_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_url_tests COMMAND popterm_url_tests)

# InputRouter: strip/menu/terminal ownership, click counting, key repeats.
add_executable(popterm_input_tests
    tests/test_input.cpp
    src/app/InputRouter.cpp
    src/core/Scrollbar.cpp
    src/core/TabBarLayout.cpp
    src/core/Hotkey.cpp
)
target_include_directories(popterm_input_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_input_tests PRIVATE PkgConfig::SDL3)
target_compile_options(popterm_input_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_input_tests COMMAND popterm_input_tests)

# Visibility state machine: prompt wait, toggle reversal, focus-loss delay.
add_executable(popterm_presentation_tests
    tests/test_presentation.cpp
    src/app/PresentationController.cpp
)
target_include_directories(popterm_presentation_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_presentation_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_presentation_tests COMMAND popterm_presentation_tests)

# WindowController SDL adapter: real SDL_Window calls under the dummy video
# driver. No display required; the test skips cleanly when SDL has no dummy
# driver. App::Impl itself has no harness (see docs/architecture-refactor.md).
add_executable(popterm_window_tests
    tests/test_window.cpp
    src/app/WindowController.cpp
    src/app/PresentationController.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_window_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_window_tests PRIVATE PkgConfig::SDL3)
target_compile_options(popterm_window_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_window_tests COMMAND popterm_window_tests)

# Platform seam: IPlatform no-op defaults, capability flags and the ITray hook,
# plus the pure Wayland startup decision (testable without a Linux session).
# No SDL window is created, so the test is generic across platform backends.
add_executable(popterm_platform_tests
    tests/test_platform.cpp
    src/platform/PlatformStartup.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_platform_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_platform_tests PRIVATE PkgConfig::SDL3)
target_compile_options(popterm_platform_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_platform_tests COMMAND popterm_platform_tests)

# PTY spawn/terminate: controlling terminal, exit status, non-blocking
# teardown and child reaping.
add_executable(popterm_pty_tests
    tests/test_pty.cpp
    src/term/Pty.cpp
    src/term/WriteQueue.cpp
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
    src/term/WriteQueue.cpp
    src/term/ChildReaper.cpp
    src/term/IoThread.cpp
    src/term/VTermEngine.cpp
    src/term/Graphics.cpp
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
    src/term/WriteQueue.cpp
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
    src/core/Toml.cpp
)
target_include_directories(popterm_theme_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_theme_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_theme_tests COMMAND popterm_theme_tests)

# Theme picker choices + settings validation shared with SettingsWindow.
add_executable(popterm_theme_selection_tests
    tests/test_theme_selection.cpp
    src/app/ThemeSelection.cpp
    src/app/Config.cpp
    src/app/ConfigSchema.cpp
    src/core/Theme.cpp
    src/core/ThemeIO.cpp
    src/core/Locale.cpp
    src/core/Hotkey.cpp
    src/core/Log.cpp
    src/core/Toml.cpp
)
target_include_directories(popterm_theme_selection_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(popterm_theme_selection_tests PRIVATE PkgConfig::SDL3)
target_compile_options(popterm_theme_selection_tests PRIVATE -Wall -Wextra)
if(APPLE)
    target_link_libraries(popterm_theme_selection_tests PRIVATE
        "-framework CoreFoundation")
endif()
add_test(NAME popterm_theme_selection_tests
         COMMAND popterm_theme_selection_tests)

# Grid layout arithmetic: cell fitting, content size, hit-test clamping.
add_executable(popterm_grid_tests
    tests/test_grid.cpp
    src/core/GridGeometry.cpp
)
target_include_directories(popterm_grid_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_grid_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_grid_tests COMMAND popterm_grid_tests)

# Scrollbar arithmetic: thumb sizing, offset/position mapping and its inverse.
# Pure code only (no SDL, no window).
add_executable(popterm_scrollbar_tests
    tests/test_scrollbar.cpp
    src/core/Scrollbar.cpp
)
target_include_directories(popterm_scrollbar_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_scrollbar_tests PRIVATE -Wall -Wextra)
add_test(NAME popterm_scrollbar_tests COMMAND popterm_scrollbar_tests)

# CLI usage errors for --import-theme / --scheme (exit codes, no startup).
add_test(NAME popterm_cli_tests
    COMMAND ${CMAKE_COMMAND}
        -DPOPTERM=$<TARGET_FILE:popterm>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli.cmake)

# PTY spawn/teardown timings (not a pass/fail test).
add_executable(popterm_bench_pty
    tests/bench_pty.cpp
    src/term/Pty.cpp
    src/term/WriteQueue.cpp
    src/term/ChildReaper.cpp
    src/core/Log.cpp
)
target_include_directories(popterm_bench_pty
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(popterm_bench_pty PRIVATE -Wall -Wextra)
