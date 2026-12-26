# Third-party discovery and version gates.
#
# SDL3 and FreeType are looked up through their CMake packages first (which
# supports non-pkg-config prefixes and cross toolchains) and through
# pkg-config second. HarfBuzz is optional; X11, dbus-1 and wayland-client
# belong to the Linux platform target and are handled in
# src/platform/CMakeLists.txt.

include(HeaderVersion)

# pkg-config is only a fallback. CMake config packages are preferred, so a
# toolchain that ships SDL3/FreeType config files but no pkg-config executable
# still configures; pkg_check_modules is guarded below.
find_package(PkgConfig QUIET)

# --- SDL3 ------------------------------------------------------------------
find_package(SDL3 3.4 CONFIG QUIET)
if(SDL3_FOUND AND TARGET SDL3::SDL3)
    set(POPTERM_SDL3_TARGET SDL3::SDL3)
else()
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(SDL3 QUIET IMPORTED_TARGET "sdl3>=3.4")
    endif()
    if(TARGET PkgConfig::SDL3)
        set(POPTERM_SDL3_TARGET PkgConfig::SDL3)
    else()
        # pkg_check_modules' REQUIRED failure is one terse line and says
        # nothing about how to fix it. Report what is installed plus the
        # platform hint instead.
        set(_popterm_sdl3_installed "")
        set(_popterm_sdl3_result 1)
        if(PKG_CONFIG_FOUND)
            execute_process(
                COMMAND ${PKG_CONFIG_EXECUTABLE} --modversion sdl3
                RESULT_VARIABLE _popterm_sdl3_result
                OUTPUT_VARIABLE _popterm_sdl3_installed
                ERROR_QUIET
                OUTPUT_STRIP_TRAILING_WHITESPACE)
        endif()
        if(NOT PKG_CONFIG_FOUND)
            set(_popterm_sdl3_state "pkg-config not found")
        elseif(_popterm_sdl3_result EQUAL 0 AND _popterm_sdl3_installed)
            set(_popterm_sdl3_state
                "detected ${_popterm_sdl3_installed}, need 3.4 or newer")
        else()
            set(_popterm_sdl3_state "not found")
        endif()
        message(FATAL_ERROR
            "popterm requires SDL3 3.4 or newer (${_popterm_sdl3_state}).\n"
            "Install SDL3 3.4 or newer:\n"
            "  macOS:         brew install sdl3\n"
            "  Debian/Ubuntu: SDL3 3.4 is not packaged in Debian 12 / Ubuntu "
            "22.04; build\n"
            "                 it from source (https://github.com/libsdl-org/SDL) "
            "so that\n"
            "                 `pkg-config --modversion sdl3` reports at least "
            "3.4.")
    endif()
endif()
message(STATUS
    "popterm: SDL3 ${SDL3_VERSION} -> ${POPTERM_SDL3_TARGET}")

# --- FreeType --------------------------------------------------------------
find_package(Freetype 2.5.0 QUIET)
if(Freetype_FOUND AND TARGET Freetype::Freetype)
    set(POPTERM_FREETYPE_TARGET Freetype::Freetype)
else()
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(FREETYPE QUIET IMPORTED_TARGET "freetype2>=2.5.0")
    endif()
    if(NOT TARGET PkgConfig::FREETYPE)
        message(FATAL_ERROR
            "popterm requires FreeType 2.5.0 or newer.\n"
            "Install FreeType 2.5.0 or newer:\n"
            "  macOS:         brew install freetype\n"
            "  Debian/Ubuntu: sudo apt install libfreetype-dev")
    endif()
    set(POPTERM_FREETYPE_TARGET PkgConfig::FREETYPE)
endif()

# The pkg-config `Version` field is the libtool version on upstream builds
# (Homebrew reports 26.7.20 for FreeType 2.15.0), so a version constraint
# alone cannot reject a 2.4 release. Check the release macros from the header
# we actually compile against. 2.5.0 is the first release with FT_LOAD_COLOR
# and FT_PIXEL_MODE_BGRA, the two version-gated APIs used by
# FontProviderFreeType.cpp (it does not use FT_Palette_*).
set(_popterm_ft_dirs ${FREETYPE_INCLUDE_DIRS})
if(NOT _popterm_ft_dirs)
    get_target_property(_popterm_ft_dirs ${POPTERM_FREETYPE_TARGET}
                        INTERFACE_INCLUDE_DIRECTORIES)
endif()
set(_popterm_ft_header "")
foreach(_dir ${_popterm_ft_dirs})
    if(EXISTS "${_dir}/freetype/freetype.h")
        set(_popterm_ft_header "${_dir}/freetype/freetype.h")
        break()
    endif()
endforeach()
if(NOT _popterm_ft_header)
    message(FATAL_ERROR
        "cannot find freetype/freetype.h in the FreeType include directories "
        "(${_popterm_ft_dirs})")
endif()
popterm_header_version(
    "${_popterm_ft_header}" "FREETYPE_" _popterm_ft_release)
if(_popterm_ft_release VERSION_LESS 2.5.0)
    message(FATAL_ERROR
        "popterm requires FreeType 2.5.0 or newer (FT_LOAD_COLOR and "
        "FT_PIXEL_MODE_BGRA); found ${_popterm_ft_release}.")
endif()
message(STATUS
    "popterm: FreeType ${_popterm_ft_release} -> ${POPTERM_FREETYPE_TARGET}")

# --- fmt -------------------------------------------------------------------
# Log formatting. 9.1 matches what Debian 12 and Ubuntu 24.04 ship; it is the
# project's floor, and older distributions build fmt from source.
find_package(fmt 9.1 CONFIG QUIET)
if(fmt_FOUND AND TARGET fmt::fmt)
    set(POPTERM_FMT_TARGET fmt::fmt)
    set(_popterm_fmt_version "${fmt_VERSION}")
else()
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(FMT QUIET IMPORTED_TARGET "fmt>=9.1")
    endif()
    if(TARGET PkgConfig::FMT)
        set(POPTERM_FMT_TARGET PkgConfig::FMT)
        set(_popterm_fmt_version "${FMT_VERSION}")
    else()
        set(_popterm_fmt_installed "")
        set(_popterm_fmt_result 1)
        if(PKG_CONFIG_FOUND)
            execute_process(
                COMMAND ${PKG_CONFIG_EXECUTABLE} --modversion fmt
                RESULT_VARIABLE _popterm_fmt_result
                OUTPUT_VARIABLE _popterm_fmt_installed
                ERROR_QUIET
                OUTPUT_STRIP_TRAILING_WHITESPACE)
        endif()
        if(NOT PKG_CONFIG_FOUND)
            set(_popterm_fmt_state "pkg-config not found")
        elseif(_popterm_fmt_result EQUAL 0 AND _popterm_fmt_installed)
            set(_popterm_fmt_state
                "detected ${_popterm_fmt_installed}, need 9.1 or newer")
        else()
            set(_popterm_fmt_state "not found")
        endif()
        message(FATAL_ERROR
            "popterm requires fmt 9.1 or newer (${_popterm_fmt_state}).\n"
            "Install fmt 9.1 or newer:\n"
            "  macOS:         brew install fmt\n"
            "  Debian/Ubuntu: sudo apt install libfmt-dev\n"
            "  Older distros: build fmt from source "
            "(https://github.com/fmtlib/fmt)")
    endif()
endif()
message(STATUS
    "popterm: fmt ${_popterm_fmt_version} -> ${POPTERM_FMT_TARGET}")

# --- fontconfig (Linux) ----------------------------------------------------
# The settings panel resolves its default UI faces through the system font
# service: fontconfig on Linux, CoreText on macOS (a system framework, no
# external dependency). fontconfig is part of every graphical Linux desktop,
# but its development files are still needed at configure time.
if(UNIX AND NOT APPLE)
    set(POPTERM_FONTCONFIG_TARGET "")
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(FONTCONFIG QUIET IMPORTED_TARGET fontconfig)
    endif()
    if(TARGET PkgConfig::FONTCONFIG)
        set(POPTERM_FONTCONFIG_TARGET PkgConfig::FONTCONFIG)
        message(STATUS
            "popterm: fontconfig ${FONTCONFIG_VERSION} -> "
            "${POPTERM_FONTCONFIG_TARGET}")
    else()
        message(FATAL_ERROR
            "popterm requires fontconfig to resolve the system UI font.\n"
            "Install fontconfig development files:\n"
            "  Debian/Ubuntu: sudo apt install libfontconfig-dev")
    endif()
endif()

# --- libcurl (Linux) -------------------------------------------------------
# Update checks and downloads use libcurl on Linux; macOS uses NSURLSession.
# 7.68 is the floor for the timeout and content-length APIs used by the
# transport. find_package(CURL) is tried first so a CMake toolchain with its
# own curl prefix works; pkg-config is the fallback.
if(UNIX AND NOT APPLE)
    set(POPTERM_CURL_TARGET "")
    find_package(CURL QUIET)
    if(CURL_FOUND AND TARGET CURL::libcurl AND
       CURL_VERSION_STRING VERSION_GREATER_EQUAL 7.68)
        set(POPTERM_CURL_TARGET CURL::libcurl)
        set(_popterm_curl_version "${CURL_VERSION_STRING}")
    elseif(PKG_CONFIG_FOUND)
        pkg_check_modules(CURL QUIET IMPORTED_TARGET "libcurl>=7.68")
        if(TARGET PkgConfig::CURL)
            set(POPTERM_CURL_TARGET PkgConfig::CURL)
            set(_popterm_curl_version "${CURL_VERSION}")
        endif()
    endif()
    if(NOT POPTERM_CURL_TARGET)
        message(FATAL_ERROR
            "popterm requires libcurl 7.68 or newer for update checks.\n"
            "Install libcurl development files:\n"
            "  Debian/Ubuntu: sudo apt install libcurl4-openssl-dev")
    endif()
    message(STATUS
        "popterm: libcurl ${_popterm_curl_version} -> "
        "${POPTERM_CURL_TARGET}")
endif()

# --- HarfBuzz (optional) ---------------------------------------------------
# When present, one grapheme cluster (a base codepoint plus its combining
# marks / ZWJ parts) is shaped as a unit; without it the renderer layers the
# codepoints with FreeType alone. Detection is never fatal and
# -DPOPTERM_WITH_HARFBUZZ=OFF is the supported way to build the fallback path.
# 2.6.0 is the first release with hb_ft_font_create_referenced(), which the
# shaping path needs to share the FreeType faces.
option(POPTERM_WITH_HARFBUZZ
    "Shape grapheme clusters with HarfBuzz when it is installed" ON)

set(POPTERM_HARFBUZZ_ENABLED FALSE)
set(POPTERM_HARFBUZZ_TARGET "")
if(POPTERM_WITH_HARFBUZZ)
    find_package(harfbuzz 2.6 CONFIG QUIET)
    if(harfbuzz_FOUND AND TARGET harfbuzz::harfbuzz)
        set(POPTERM_HARFBUZZ_ENABLED TRUE)
        set(POPTERM_HARFBUZZ_TARGET harfbuzz::harfbuzz)
        set(_popterm_hb_version "${harfbuzz_VERSION}")
    else()
        if(PKG_CONFIG_FOUND)
            pkg_check_modules(HARFBUZZ QUIET IMPORTED_TARGET "harfbuzz>=2.6")
        endif()
        if(TARGET PkgConfig::HARFBUZZ)
            set(POPTERM_HARFBUZZ_ENABLED TRUE)
            set(POPTERM_HARFBUZZ_TARGET PkgConfig::HARFBUZZ)
            set(_popterm_hb_version "${HARFBUZZ_VERSION}")
        endif()
    endif()
endif()

if(POPTERM_HARFBUZZ_ENABLED)
    message(STATUS
        "popterm: harfbuzz ${_popterm_hb_version} found -> grapheme clusters "
        "are shaped (HarfBuzz)")
elseif(POPTERM_WITH_HARFBUZZ)
    message(STATUS
        "popterm: harfbuzz not found -> grapheme clusters use the FreeType "
        "layering fallback")
else()
    message(STATUS
        "popterm: harfbuzz disabled by POPTERM_WITH_HARFBUZZ=OFF -> grapheme "
        "clusters use the FreeType layering fallback")
endif()
