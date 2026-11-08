# popterm_render: glyph atlas, text shaping, painters and the SDL renderer
# adapter.
#
# SDL is PUBLIC because Painter.h, TextPainter.h and ImagePainter.h include
# SDL3 headers. FreeType and HarfBuzz are implementation details of
# FontProviderFreeType.cpp and stay PRIVATE.

add_library(popterm_render STATIC
    FontProviderFreeType.cpp
    GlyphAtlas.cpp
    GridPainter.cpp
    ImagePainter.cpp
    MarkerRailPainter.cpp
    MenuPainter.cpp
    PaintMath.cpp
    Painter.cpp
    RailTooltipPainter.cpp
    Renderer.cpp
    ScrollbarPainter.cpp
    SearchPainter.cpp
    TabBarPainter.cpp
    TextPainter.cpp
)
add_library(popterm::render ALIAS popterm_render)

target_link_libraries(popterm_render
    PUBLIC popterm_term ${POPTERM_SDL3_TARGET}
    PRIVATE ${POPTERM_FREETYPE_TARGET})

if(POPTERM_HARFBUZZ_ENABLED)
    target_link_libraries(popterm_render PRIVATE ${POPTERM_HARFBUZZ_TARGET})
    target_compile_definitions(popterm_render PRIVATE POPTERM_HAVE_HARFBUZZ=1)
endif()
