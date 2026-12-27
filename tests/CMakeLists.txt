# One executable per test source. Tests link the same module libraries the
# application links, so every production translation unit is compiled once
# with the app's compile definitions, and the link graph stays the single
# source of truth for dependencies.
#
# popterm_flags is linked explicitly so a test source that only includes
# headers still gets C++23, the include root, POPTERM_VERSION and Threads.
#
# The directory is always added so the benchmark below is available even with
# -DBUILD_TESTING=OFF; the pass/fail test executables live in the guard.

if(BUILD_TESTING)

function(popterm_add_test name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE popterm_flags)
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES
        TIMEOUT 120
        LABELS "unit"
        SKIP_RETURN_CODE 77)
endfunction()

# --- pure core -------------------------------------------------------------
popterm_add_test(popterm_tests test_main.cpp)
target_link_libraries(popterm_tests PRIVATE popterm_core)

popterm_add_test(popterm_locale_tests test_locale.cpp)
target_link_libraries(popterm_locale_tests PRIVATE popterm_core)

popterm_add_test(popterm_log_tests test_log.cpp)
target_link_libraries(popterm_log_tests PRIVATE popterm_core)

popterm_add_test(popterm_processname_tests test_processname.cpp)
target_link_libraries(popterm_processname_tests PRIVATE popterm_core)

popterm_add_test(popterm_tabbar_tests test_tabbar.cpp)
target_link_libraries(popterm_tabbar_tests PRIVATE popterm_core)

popterm_add_test(popterm_url_tests test_url.cpp)
target_link_libraries(popterm_url_tests PRIVATE popterm_core)

popterm_add_test(popterm_grid_tests test_grid.cpp)
target_link_libraries(popterm_grid_tests PRIVATE popterm_core)

popterm_add_test(popterm_panes_tests test_panes.cpp)
target_link_libraries(popterm_panes_tests PRIVATE popterm_core)

popterm_add_test(popterm_scrollbar_tests test_scrollbar.cpp)
target_link_libraries(popterm_scrollbar_tests PRIVATE popterm_core)

popterm_add_test(popterm_commandmark_tests test_commandmark.cpp)
target_link_libraries(popterm_commandmark_tests PRIVATE popterm_core)

popterm_add_test(popterm_rail_tests test_rail.cpp)
target_link_libraries(popterm_rail_tests PRIVATE popterm_core)

popterm_add_test(popterm_theme_tests test_theme.cpp)
target_link_libraries(popterm_theme_tests PRIVATE popterm_core)

popterm_add_test(popterm_hotkey_tests test_hotkey.cpp)
target_link_libraries(popterm_hotkey_tests PRIVATE
    popterm_core ${POPTERM_SDL3_TARGET})

popterm_add_test(popterm_pixel_density_tests test_pixel_density.cpp)
target_link_libraries(popterm_pixel_density_tests PRIVATE popterm_core)

popterm_add_test(popterm_mappedfile_tests test_mappedfile.cpp)
target_link_libraries(popterm_mappedfile_tests PRIVATE popterm_core)

popterm_add_test(popterm_memory_tests test_memory.cpp)
target_link_libraries(popterm_memory_tests PRIVATE popterm_core)

popterm_add_test(popterm_sha256_tests test_sha256.cpp)
target_link_libraries(popterm_sha256_tests PRIVATE popterm_core)

# --- configuration layer ---------------------------------------------------
popterm_add_test(popterm_config_tests test_config.cpp)
target_link_libraries(popterm_config_tests PRIVATE popterm_config)

popterm_add_test(popterm_schema_tests test_schema.cpp)
target_link_libraries(popterm_schema_tests PRIVATE popterm_config)

popterm_add_test(popterm_theme_selection_tests test_theme_selection.cpp)
target_link_libraries(popterm_theme_selection_tests PRIVATE popterm_config)

popterm_add_test(popterm_fontcatalog_tests test_fontcatalog.cpp)
target_link_libraries(popterm_fontcatalog_tests PRIVATE popterm_config)

popterm_add_test(popterm_systemfonts_tests test_systemfonts.cpp)
target_link_libraries(popterm_systemfonts_tests PRIVATE popterm_config)

popterm_add_test(popterm_shell_integration_tests test_shell_integration.cpp)
target_link_libraries(popterm_shell_integration_tests PRIVATE popterm_config)

# --- terminal core ---------------------------------------------------------
popterm_add_test(popterm_term_tests test_term.cpp)
target_link_libraries(popterm_term_tests PRIVATE popterm_term)

popterm_add_test(popterm_graphics_tests test_graphics.cpp)
target_link_libraries(popterm_graphics_tests PRIVATE popterm_term)

popterm_add_test(popterm_reclaim_tests test_reclaim.cpp)
target_link_libraries(popterm_reclaim_tests PRIVATE popterm_term)

popterm_add_test(popterm_pty_tests test_pty.cpp)
target_link_libraries(popterm_pty_tests PRIVATE popterm_term)

popterm_add_test(popterm_io_tests test_io.cpp)
target_link_libraries(popterm_io_tests PRIVATE popterm_term)

popterm_add_test(popterm_pty_nodispatch pty_nodispatch.cpp)
target_link_libraries(popterm_pty_nodispatch PRIVATE popterm_term)

# --- renderer --------------------------------------------------------------
popterm_add_test(popterm_image_tests test_image.cpp)
target_link_libraries(popterm_image_tests PRIVATE popterm_render)

popterm_add_test(popterm_font_tests test_font.cpp)
target_link_libraries(popterm_font_tests PRIVATE popterm_render)

popterm_add_test(popterm_shaping_tests test_shaping.cpp)
target_link_libraries(popterm_shaping_tests PRIVATE popterm_render)

popterm_add_test(popterm_lazy_font_tests test_lazy_font.cpp)
target_link_libraries(popterm_lazy_font_tests PRIVATE popterm_render)

popterm_add_test(popterm_painter_tests test_painters.cpp)
target_link_libraries(popterm_painter_tests PRIVATE popterm_render)

popterm_add_test(popterm_railpainter_tests test_railpainter.cpp)
target_link_libraries(popterm_railpainter_tests PRIVATE popterm_render)

popterm_add_test(popterm_render_animation_tests test_render_animation.cpp)
target_link_libraries(popterm_render_animation_tests PRIVATE popterm_render)

popterm_add_test(popterm_atlas_tests test_atlas.cpp)
target_link_libraries(popterm_atlas_tests PRIVATE popterm_render)

# --- application / platform ------------------------------------------------
popterm_add_test(popterm_input_tests test_input.cpp)
target_link_libraries(popterm_input_tests PRIVATE
    popterm_app ${POPTERM_SDL3_TARGET})

popterm_add_test(popterm_presentation_tests test_presentation.cpp)
target_link_libraries(popterm_presentation_tests PRIVATE popterm_app)

popterm_add_test(popterm_window_tests test_window.cpp)
target_link_libraries(popterm_window_tests PRIVATE
    popterm_app ${POPTERM_SDL3_TARGET})
target_compile_definitions(popterm_window_tests PRIVATE
    POPTERM_TEST_ICON_PATH="${PROJECT_SOURCE_DIR}/packaging/linux/popterm.png")

popterm_add_test(popterm_session_tests test_session.cpp)
target_link_libraries(popterm_session_tests PRIVATE popterm_app)

popterm_add_test(popterm_clipboard_tests test_clipboard.cpp)
target_link_libraries(popterm_clipboard_tests PRIVATE popterm_app)

popterm_add_test(popterm_text_input_tests test_text_input.cpp)
target_link_libraries(popterm_text_input_tests PRIVATE popterm_app)

popterm_add_test(popterm_ipc_tests test_ipc.cpp)
target_link_libraries(popterm_ipc_tests PRIVATE popterm_app)

popterm_add_test(popterm_eventwake_tests test_eventwake.cpp)
target_link_libraries(popterm_eventwake_tests PRIVATE popterm_app)

popterm_add_test(popterm_update_tests test_update.cpp)
target_link_libraries(popterm_update_tests PRIVATE popterm_app)

popterm_add_test(popterm_update_service_tests test_update_service.cpp)
target_link_libraries(popterm_update_service_tests PRIVATE popterm_app)

if(UNIX AND NOT APPLE)
    # libcurl transport against a loopback HTTP server; no external network.
    popterm_add_test(popterm_http_tests test_http.cpp)
    target_link_libraries(popterm_http_tests PRIVATE
        popterm_platform_os ${POPTERM_SDL3_TARGET})
endif()

# The seam, not the OS backend: no AppKit/X11 code enters this test.
popterm_add_test(popterm_platform_tests test_platform.cpp)
target_link_libraries(popterm_platform_tests PRIVATE
    popterm_platform ${POPTERM_SDL3_TARGET})

# Linux GlobalShortcuts portal handshake against a fake portal on a private
# dbus-daemon. Built only when pkg-config finds dbus-1 dev files; the test
# itself exits 77 when dbus-daemon cannot be started.
if(UNIX AND NOT APPLE AND PKG_CONFIG_FOUND)
    pkg_check_modules(DBUS_TEST QUIET IMPORTED_TARGET dbus-1)
    if(TARGET PkgConfig::DBUS_TEST)
        popterm_add_test(popterm_portal_tests test_portal.cpp)
        target_link_libraries(popterm_portal_tests PRIVATE
            popterm_platform_os PkgConfig::DBUS_TEST ${POPTERM_SDL3_TARGET})
        popterm_add_test(popterm_notification_tests test_notifications.cpp)
        target_link_libraries(popterm_notification_tests PRIVATE
            popterm_platform_os PkgConfig::DBUS_TEST ${POPTERM_SDL3_TARGET})
    endif()
endif()

# SettingsWindow header drag: threshold, drag modes and ImGui mouse reset.
# Uses SDL's dummy video driver plus the software renderer; no display needed.
popterm_add_test(popterm_settings_tests test_settings.cpp)
target_link_libraries(popterm_settings_tests PRIVATE popterm_ui)

# --- CLI usage / persistence checks ---------------------------------------
add_test(NAME popterm_cli_tests
    COMMAND ${CMAKE_COMMAND}
        -DPOPTERM=$<TARGET_FILE:popterm>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/test_cli.cmake)

set(POPTERM_INTEGRATION_TESTS
    popterm_image_tests
    popterm_window_tests
    popterm_pty_tests
    popterm_session_tests
    popterm_ipc_tests
    popterm_pty_nodispatch
    popterm_cli_tests)
set_tests_properties(${POPTERM_INTEGRATION_TESTS} PROPERTIES
    LABELS "integration")

set_tests_properties(
    popterm_pty_tests
    popterm_session_tests
    popterm_ipc_tests
    popterm_pty_nodispatch
    popterm_cli_tests
    PROPERTIES TIMEOUT 180)

# Packaging consistency and missing-icon fallback checks need dpkg-deb; the
# script returns 77 (SKIP_RETURN_CODE) where it is unavailable.
if(UNIX AND NOT APPLE)
    add_test(NAME popterm_packaging_tests
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_packaging.sh
            ${PROJECT_SOURCE_DIR} ${PROJECT_BINARY_DIR}
            $<TARGET_FILE:popterm> ${CMAKE_COMMAND})
    set_tests_properties(popterm_packaging_tests PROPERTIES
        LABELS "integration"
        TIMEOUT 180
        SKIP_RETURN_CODE 77)

    # Benchmark plumbing needs SDL's dummy driver and POSIX tools; skip when
    # the driver is unavailable.
    add_test(NAME popterm_bench_tests
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/test_bench.sh
            $<TARGET_FILE:popterm> ${PROJECT_SOURCE_DIR})
    set_tests_properties(popterm_bench_tests PROPERTIES
        LABELS "integration"
        TIMEOUT 180
        SKIP_RETURN_CODE 77)
endif()

endif()  # BUILD_TESTING

# --- benchmarks (built, not registered as pass/fail tests) -----------------
# Not a test: available even with -DBUILD_TESTING=OFF.
add_executable(popterm_bench_pty bench_pty.cpp)
target_link_libraries(popterm_bench_pty PRIVATE popterm_term popterm_flags)
# The README addresses this tool as ./build/popterm_bench_pty; keep it next to
# the application rather than under the tests/ subdirectory.
set_target_properties(popterm_bench_pty PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})

add_executable(popterm_bench_wake bench_wake.cpp)
target_link_libraries(popterm_bench_wake PRIVATE popterm_flags)
target_compile_definitions(popterm_bench_wake PRIVATE
    POPTERM_BENCH_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
set_target_properties(popterm_bench_wake PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})

add_executable(popterm_bench_scrollback bench_scrollback.cpp)
target_link_libraries(popterm_bench_scrollback PRIVATE
    popterm_term popterm_flags)
set_target_properties(popterm_bench_scrollback PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR})
