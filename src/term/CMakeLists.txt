# popterm_term: libvterm engine, PTY, write queue, child reaper and I/O thread.
#
# libvterm and SDL are implementation details: neither vterm.h nor SDL headers
# appear in the public headers of this module.

add_library(popterm_term STATIC
    ChildReaper.cpp
    Graphics.cpp
    IoThread.cpp
    Pty.cpp
    VTermEngine.cpp
    WriteQueue.cpp
)
add_library(popterm::term ALIAS popterm_term)

target_link_libraries(popterm_term
    PUBLIC popterm_core
    PRIVATE popterm_vterm ${POPTERM_SDL3_TARGET})
