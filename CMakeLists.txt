cmake_minimum_required(VERSION 3.24)
project(popterm VERSION 0.0.1 LANGUAGES C CXX)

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
    install(FILES packaging/linux/popterm.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES packaging/linux/popterm.service
        DESTINATION lib/systemd/user)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/popterm.png")
        install(FILES packaging/linux/popterm.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps
            RENAME popterm.png)
    elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/popterm.svg")
        install(FILES packaging/linux/popterm.svg
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
            RENAME popterm.svg)
    endif()
endif()
