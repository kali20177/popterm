cmake_minimum_required(VERSION 3.24)
project(popterm VERSION 0.0.2 LANGUAGES C CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

include(CompilerChecks)
include(TargetFlags)
include(Dependencies)

if(APPLE)
    enable_language(OBJCXX)
endif()

include(CTest)

add_subdirectory(third_party)
add_subdirectory(src)
add_subdirectory(tests)

# ---------------------------------------------------------------------------
# install rules
# ---------------------------------------------------------------------------
# `cmake --install build --prefix <dir>` stages popterm.app on macOS (bundle at
# the prefix root) and bin/popterm on Linux. The release packaging scripts
# assemble their own trees, but these rules keep a plain install working.
include(GNUInstallDirs)

install(TARGETS popterm
    BUNDLE DESTINATION .
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(FILES README.md DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(FILES examples/config.toml
    DESTINATION ${CMAKE_INSTALL_DOCDIR}/examples)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
    install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
endif()

if(UNIX AND NOT APPLE)
    # Desktop entry for hotkey bindings plus a systemd user unit that starts
    # the resident instance at graphical login.
    #
    # Icon resolution mirrors packaging/linux/build-deb.sh: the first existing
    # asset in packaging/linux or assets/ is installed into the hicolor theme
    # and referenced by Icon=popterm. A tree without an asset still installs a
    # working desktop entry, just without the Icon key.
    set(POPTERM_LINUX_ICON "")
    foreach(candidate
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/popterm.png"
        "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/popterm.svg"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/popterm.png"
        "${CMAKE_CURRENT_SOURCE_DIR}/assets/popterm.svg")
        if(EXISTS "${candidate}")
            set(POPTERM_LINUX_ICON "${candidate}")
            break()
        endif()
    endforeach()

    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/popterm.desktop"
         POPTERM_DESKTOP_ENTRY)
    if(NOT POPTERM_DESKTOP_ENTRY MATCHES "\n$")
        string(APPEND POPTERM_DESKTOP_ENTRY "\n")
    endif()
    if(POPTERM_LINUX_ICON)
        string(APPEND POPTERM_DESKTOP_ENTRY "Icon=popterm\n")
        if(POPTERM_LINUX_ICON MATCHES "\\.png$")
            set(POPTERM_ICON_DESTINATION
                "${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps")
            set(POPTERM_ICON_NAME "popterm.png")
        else()
            set(POPTERM_ICON_DESTINATION
                "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps")
            set(POPTERM_ICON_NAME "popterm.svg")
        endif()
        # A build-tree executable finds the icon through SDL_GetBasePath()
        # next to itself; an installed one uses its hicolor path or XDG dirs.
        configure_file("${POPTERM_LINUX_ICON}"
            "${CMAKE_BINARY_DIR}/${POPTERM_ICON_NAME}" COPYONLY)
        install(FILES "${POPTERM_LINUX_ICON}"
            DESTINATION "${POPTERM_ICON_DESTINATION}"
            RENAME "${POPTERM_ICON_NAME}")
    endif()
    file(WRITE "${CMAKE_BINARY_DIR}/popterm.desktop"
         "${POPTERM_DESKTOP_ENTRY}")
    install(FILES "${CMAKE_BINARY_DIR}/popterm.desktop"
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES packaging/linux/popterm.service
        DESTINATION lib/systemd/user)
endif()
