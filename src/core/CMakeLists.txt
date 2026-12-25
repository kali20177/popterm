# popterm_core: low-level building blocks.
#
# Types, logging, themes, locale, hotkey parsing, geometry and the shared TOML
# scanner. fmt is the only third-party dependency that reaches consumers (the
# logging templates need it in the public header); Hotkey.cpp consumes SDL
# privately so consumers do not inherit SDL's headers through this target.

add_library(popterm_core STATIC
    Base64.cpp
    Bench.cpp
    CommandMark.cpp
    GridGeometry.cpp
    Hotkey.cpp
    HttpUrl.cpp
    Hyperlink.cpp
    Locale.cpp
    Log.cpp
    MappedFile.cpp
    Memory.cpp
    PaneTree.cpp
    ProcessName.cpp
    Rail.cpp
    Scrollbar.cpp
    Selection.cpp
    Semver.cpp
    Sha256.cpp
    TabBarLayout.cpp
    Theme.cpp
    ThemeIO.cpp
    Toml.cpp
    UrlDetect.cpp
)
add_library(popterm::core ALIAS popterm_core)

target_link_libraries(popterm_core
    PUBLIC popterm_flags ${POPTERM_FMT_TARGET}
    PRIVATE ${POPTERM_SDL3_TARGET})

# Locale.cpp reads the macOS preferred-language list through CoreFoundation.
# It used to be repeated on four test targets; declaring it here keeps every
# consumer (app and tests) consistent.
if(APPLE)
    target_link_libraries(popterm_core PRIVATE "-framework CoreFoundation")
endif()
