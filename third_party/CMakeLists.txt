# Vendored and fetched third-party libraries.
#
# Targets are namespaced (popterm_vterm / popterm_imgui) and do not link
# popterm_flags: their warning policy and language standard are their own.
# Sanitizer flags are global (see cmake/TargetFlags.cmake), so their code is
# instrumented in sanitizer builds as well.

include(HeaderVersion)

# --- libvterm --------------------------------------------------------------
set(POPTERM_VTERM_DIR ${PROJECT_SOURCE_DIR}/third_party/libvterm)

# The engine is written against the libvterm 0.3 API; a minor bump changes the
# callback/state layout. Fail at configure time with the vendored version
# instead of a wall of C compiler errors.
popterm_header_version(
    "${POPTERM_VTERM_DIR}/include/vterm.h"
    "VTERM_VERSION_" _popterm_vterm_version)
if(_popterm_vterm_version VERSION_LESS 0.3 OR
   NOT _popterm_vterm_version VERSION_LESS 0.4)
    message(FATAL_ERROR
        "vendored libvterm must be 0.3.x (third_party/libvterm); found "
        "${_popterm_vterm_version}. Update the vendored tree and "
        "docs/dependencies.md together.")
endif()

# Explicit list: a GLOB without CONFIGURE_DEPENDS silently misses files when
# the vendored tree is replaced.
set(POPTERM_VTERM_SOURCES
    ${POPTERM_VTERM_DIR}/src/encoding.c
    ${POPTERM_VTERM_DIR}/src/keyboard.c
    ${POPTERM_VTERM_DIR}/src/mouse.c
    ${POPTERM_VTERM_DIR}/src/parser.c
    ${POPTERM_VTERM_DIR}/src/pen.c
    ${POPTERM_VTERM_DIR}/src/screen.c
    ${POPTERM_VTERM_DIR}/src/state.c
    ${POPTERM_VTERM_DIR}/src/unicode.c
    ${POPTERM_VTERM_DIR}/src/vterm.c
)

add_library(popterm_vterm STATIC ${POPTERM_VTERM_SOURCES})
add_library(popterm::vterm ALIAS popterm_vterm)

target_include_directories(popterm_vterm
    PUBLIC ${POPTERM_VTERM_DIR}/include
    PRIVATE ${POPTERM_VTERM_DIR}/src)
target_compile_definitions(popterm_vterm PRIVATE
    _XOPEN_SOURCE=700 _DEFAULT_SOURCE)
set_target_properties(popterm_vterm PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON)
target_compile_options(popterm_vterm PRIVATE -w)

# --- Dear ImGui (settings UI only, created lazily on first open) -----------
include(FetchContent)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://gitee.com/kali_mufasa/imgui.git
    # v1.93.0. Pin the commit, not the tag: a tag can be moved and would
    # silently change what a fresh configure compiles. GIT_SHALLOW is
    # deliberately off because CMake only supports it with branch/tag names;
    # a depth-1 clone cannot reliably check out an arbitrary commit.
    GIT_TAG c1aaac65e896a45f81f47a4d68f9959e0f86c859
    GIT_PROGRESS TRUE
    # Never run a CMakeLists from the fetched tree: the Gitee mirror has none,
    # and upstream's own CMakeLists defines an `imgui` target that would
    # collide with ours when FETCHCONTENT_SOURCE_DIR_IMGUI points at upstream.
    # A SOURCE_SUBDIR without CMakeLists keeps MakeAvailable to population.
    SOURCE_SUBDIR popterm-no-cmake)
FetchContent_MakeAvailable(imgui)

# The tag pins v1.93.0, but -DFETCHCONTENT_SOURCE_DIR_IMGUI=... bypasses the
# tag entirely. Verify the header we actually compile so an older checkout or
# a moved tag fails here instead of with backend API errors.
set(_popterm_imgui_header ${imgui_SOURCE_DIR}/imgui.h)
popterm_header_number(
    "${_popterm_imgui_header}" "IMGUI_VERSION_NUM" _popterm_imgui_num)
if(_popterm_imgui_num LESS 19300)
    file(STRINGS "${_popterm_imgui_header}" _popterm_imgui_version_line
         REGEX "^#define[ \t]+IMGUI_VERSION[ \t]+\"")
    string(REGEX REPLACE "^.*\"([^\"]+)\".*$" "\\1" _popterm_imgui_version
           "${_popterm_imgui_version_line}")
    message(FATAL_ERROR
        "popterm requires Dear ImGui 1.93.0 or newer "
        "(IMGUI_VERSION_NUM >= 19300); ${imgui_SOURCE_DIR} reports "
        "${_popterm_imgui_version} (IMGUI_VERSION_NUM "
        "${_popterm_imgui_num}). Check the GIT_TAG or "
        "FETCHCONTENT_SOURCE_DIR_IMGUI.")
endif()

add_library(popterm_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp
)
add_library(popterm::imgui ALIAS popterm_imgui)

target_include_directories(popterm_imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends)
target_link_libraries(popterm_imgui PUBLIC ${POPTERM_SDL3_TARGET})

# ImGui supports C++11; do not compile it as C++23 just because the project
# does. The project-wide standard still applies to all first-party targets.
set_target_properties(popterm_imgui PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    CXX_CLANG_TIDY "")
target_compile_options(popterm_imgui PRIVATE -w)
