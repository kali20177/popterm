# popterm_platform is the platform seam: IPlatform.h plus the pure Wayland
# startup decision and the process-directory query (a plain POSIX/libproc call
# that pulls in no GUI toolkit, so the test binary can exercise it).
# popterm_platform_os is the real backend (AppKit/Carbon or X11/dbus) and is
# only linked by the application target.
#
# Keeping the seam separate lets test_platform exercise capability defaults and
# startup decisions without pulling a GUI toolkit into the test binary.

add_library(popterm_platform STATIC
    PlatformStartup.cpp
    DisplayBounds.cpp
    ProcessCwd.cpp
)
add_library(popterm::platform ALIAS popterm_platform)

target_link_libraries(popterm_platform
    PUBLIC popterm_core
    PRIVATE ${POPTERM_SDL3_TARGET})

if(APPLE)
    add_library(popterm_platform_os STATIC
        macos/MacHttp.mm
        macos/MacPlatform.mm
        macos/MacTray.mm
    )
    add_library(popterm::platform_os ALIAS popterm_platform_os)

    target_link_libraries(popterm_platform_os
        PUBLIC popterm_platform
        PRIVATE ${POPTERM_SDL3_TARGET}
                "-framework Cocoa"
                "-framework Carbon"
                "-framework CoreFoundation"
                "-framework Foundation"
                "-framework UserNotifications")
    set_target_properties(popterm_platform_os PROPERTIES
        OBJCXX_STANDARD 23
        OBJCXX_STANDARD_REQUIRED ON
        OBJCXX_EXTENSIONS OFF)

elseif(UNIX)
    add_library(popterm_platform_os STATIC
        linux/LinuxHttp.cpp
        linux/LinuxPlatform.cpp
        linux/LinuxGlobalShortcuts.cpp
        linux/LinuxNotifications.cpp
        linux/LinuxTray.cpp
    )
    add_library(popterm::platform_os ALIAS popterm_platform_os)

    # LinuxPlatform.cpp includes Xlib unconditionally: global hotkeys use a
    # dedicated X11 connection. Treating X11 as optional here only moved the
    # failure from configure time to a compiler error.
    find_package(X11 REQUIRED)
    target_link_libraries(popterm_platform_os
        PUBLIC popterm_platform
        PRIVATE ${POPTERM_SDL3_TARGET} X11::X11 ${POPTERM_CURL_TARGET})

    # Optional D-Bus dependency: the StatusNotifierItem tray (LinuxTray.cpp),
    # desktop notifications (LinuxNotifications.cpp) and GlobalShortcuts portal
    # hotkeys (LinuxGlobalShortcuts.cpp) need libdbus-1.
    # Detection is never fatal - without it those backends compile to
    # documented no-ops and capabilities().tray/notifications/globalShortcutsPortal
    # stay false, so a plain build (or a system without D-Bus development
    # headers) keeps working.
    # DBus detection needs pkg-config; without it both are simply disabled.
    set(DBUS_FOUND FALSE)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(DBUS QUIET IMPORTED_TARGET dbus-1)
    endif()
    if(DBUS_FOUND)
        target_link_libraries(popterm_platform_os PRIVATE PkgConfig::DBUS)
        target_compile_definitions(popterm_platform_os
            PRIVATE POPTERM_HAVE_DBUS=1)
        message(STATUS
            "popterm: dbus-1 ${DBUS_VERSION} found -> Linux tray "
            "(StatusNotifierItem), desktop notifications and GlobalShortcuts "
            "portal enabled")
    else()
        message(STATUS
            "popterm: dbus-1 not found -> Linux tray, desktop notifications "
            "and GlobalShortcuts portal disabled (X11 hotkey and desktop "
            "shortcut/IPC still work; install libdbus-1-dev to enable them)")
    endif()

    # Optional Wayland client dependency: native xdg_toplevel.move for
    # dragging the popup and settings windows, xdg-activation-v1 for portal
    # activation tokens, and primary-selection protocol detection. Missing
    # headers only disable these Wayland paths; all other behavior stays.
    set(WAYLAND_CLIENT_FOUND FALSE)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(WAYLAND_CLIENT QUIET IMPORTED_TARGET wayland-client)
    endif()
    if(WAYLAND_CLIENT_FOUND)
        target_sources(popterm_platform_os PRIVATE
            linux/WaylandWindowMove.cpp
            linux/WaylandActivation.cpp
            linux/WaylandPrimarySelection.cpp)
        target_link_libraries(popterm_platform_os
            PRIVATE PkgConfig::WAYLAND_CLIENT)
        target_compile_definitions(popterm_platform_os
            PRIVATE POPTERM_HAVE_WAYLAND=1)
        message(STATUS
            "popterm: wayland-client ${WAYLAND_CLIENT_VERSION} found -> "
            "Wayland window drag, activation and primary selection enabled")
    else()
        message(STATUS
            "popterm: wayland-client not found -> Wayland window drag, "
            "activation and primary selection disabled (install libwayland-dev "
            "to enable them)")
    endif()

else()
    message(FATAL_ERROR "popterm supports macOS and Linux only")
endif()
