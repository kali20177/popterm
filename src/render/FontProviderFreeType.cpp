// FreeType-backed font provider: a primary monospace face for metrics plus a
// fallback chain (CJK, symbols, colour emoji) looked up per codepoint.
#include <ft2build.h>
#include FT_FREETYPE_H

#if defined(POPTERM_HAVE_HARFBUZZ)
#include <hb-ft.h>
#include <hb.h>
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "core/Log.h"
#include "render/FontProvider.h"

namespace pt {

namespace {

void setFtError(std::string* err, const char* what, FT_Error code) {
    if (!err) return;
    *err = std::string(what) + " failed (FreeType error " +
           std::to_string(static_cast<int>(code)) + ")";
}

#if defined(__APPLE__)
// Menlo first: it is the Terminal.app default and has a predictable Regular
// face. SFNSMono.ttf is a variable font whose default instance is Light, which
// renders visibly softer/lighter at terminal sizes.
const char* const kDefaultFontPaths[] = {
    "/System/Library/Fonts/Menlo.ttc",
    "/System/Library/Fonts/SFNSMono.ttf",
    "/System/Library/Fonts/Supplemental/Andale Mono.ttf",
};
// Ordered cheapest/best first; colour emoji is last because the 190 MB file is
// only mmapped and touched when an emoji is actually drawn.
const char* const kFallbackFontPaths[] = {
    "/System/Library/Fonts/Hiragino Sans GB.ttc",
    "/System/Library/Fonts/Supplemental/Arial Unicode.ttf",
    "/System/Library/Fonts/Apple Symbols.ttf",
    "/System/Library/Fonts/Apple Color Emoji.ttc",
};
#elif defined(__linux__)
const char* const kDefaultFontPaths[] = {
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
    "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
};
const char* const kFallbackFontPaths[] = {
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJKsc-Regular.otf",
    "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/noto/NotoColorEmoji.ttf",
    "/usr/share/fonts/truetype/ancient-scripts/Symbola.ttf",
};
#else
const char* const kDefaultFontPaths[] = {
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
    "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
};
const char* const kFallbackFontPaths[] = {
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
};
#endif

// Nerd Fonts are the de-facto source for the Powerline/devicon/Material icons
// shells print (lsd/eza/oh-my-zsh). The primary mono face has none of those
// codepoints, so without a patched font in the chain they render blank while
// keeping their width. Prefer the "Mono" variants: their glyphs match a single
// cell, so they line up with the primary metrics.
std::vector<std::string> discoverNerdFonts() {
    namespace fs = std::filesystem;
    std::vector<std::string> dirs;
#if defined(__APPLE__)
    if (const char* home = std::getenv("HOME")) {
        dirs.push_back(std::string(home) + "/Library/Fonts");
    }
    dirs.push_back("/Library/Fonts");
#else
    if (const char* home = std::getenv("HOME")) {
        dirs.push_back(std::string(home) + "/.local/share/fonts");
        dirs.push_back(std::string(home) + "/.fonts");
    }
    dirs.push_back("/usr/local/share/fonts");
    dirs.push_back("/usr/share/fonts");
#endif

    std::vector<std::string> found;
    std::vector<std::string> loose;
    std::error_code ec;
    for (const std::string& dir : dirs) {
        if (!fs::is_directory(dir, ec)) continue;
        const auto options =
            fs::directory_options::skip_permission_denied;
#if defined(__APPLE__)
        const fs::directory_iterator end;
        for (fs::directory_iterator it(dir, options, ec); it != end;
             it.increment(ec)) {
            if (ec) break;
#else
        // Distribution font trees are nested by family; macOS font folders
        // are flat.
        for (fs::recursive_directory_iterator it(dir, options, ec), end;
             it != end; it.increment(ec)) {
            if (ec) break;
#endif
            if (!it->is_regular_file(ec)) continue;
            const std::string ext = it->path().extension().string();
            if (ext != ".ttf" && ext != ".otf" && ext != ".ttc") continue;

            // Normalise so "JetBrainsMono Nerd Font Mono" matches too.
            std::string key;
            for (char c : it->path().filename().string()) {
                const unsigned char u = static_cast<unsigned char>(c);
                if (std::isalnum(u)) {
                    key.push_back(static_cast<char>(std::tolower(u)));
                }
            }
            if (!key.contains("nerdfont")) continue;
            if (!key.contains("regular")) continue;
            // "NerdFontMono" variants are one cell per glyph; the plain ones
            // have double-width icons that would misalign the grid.
            if (key.contains("nerdfontmono")) {
                found.push_back(it->path().string());
            } else {
                loose.push_back(it->path().string());
            }
        }
        if (found.size() >= 4) break;
    }
    if (found.empty()) found = loose;
    std::sort(found.begin(), found.end());
    if (found.size() > 4) found.resize(4);
    return found;
}

int scaleRound(int value, double scale) {
    return static_cast<int>(std::lround(static_cast<double>(value) * scale));
}

// Box-filter resample of an A8 image (also used at scale 1 as a strided copy).
std::vector<uint8_t> resampleGray(const uint8_t* src, int sw, int sh,
                                  int pitch, int dw, int dh) {
    std::vector<uint8_t> out(static_cast<size_t>(dw) * static_cast<size_t>(dh),
                             0);
    const double sx = static_cast<double>(sw) / dw;
    const double sy = static_cast<double>(sh) / dh;
    for (int dy = 0; dy < dh; ++dy) {
        int y0 = static_cast<int>(dy * sy);
        int y1 = static_cast<int>(std::ceil((dy + 1) * sy));
        y0 = std::clamp(y0, 0, sh - 1);
        y1 = std::clamp(y1, y0 + 1, sh);
        for (int dx = 0; dx < dw; ++dx) {
            int x0 = static_cast<int>(dx * sx);
            int x1 = static_cast<int>(std::ceil((dx + 1) * sx));
            x0 = std::clamp(x0, 0, sw - 1);
            x1 = std::clamp(x1, x0 + 1, sw);

            uint32_t sum = 0;
            uint32_t count = 0;
            for (int y = y0; y < y1; ++y) {
                const uint8_t* row =
                    src + static_cast<std::ptrdiff_t>(y) * pitch;
                for (int x = x0; x < x1; ++x) {
                    sum += row[x];
                    ++count;
                }
            }
            out[static_cast<size_t>(dy) * dw + dx] =
                count ? static_cast<uint8_t>((sum + count / 2) / count) : 0;
        }
    }
    return out;
}

// Box-filter resample of a premultiplied BGRA image, returning straight-alpha
// RGBA (SDL_BLENDMODE_BLEND expects straight alpha; FreeType hands us
// premultiplied channels).
std::vector<uint8_t> resampleBGRA(const uint8_t* src, int sw, int sh,
                                  int pitch, int dw, int dh) {
    std::vector<uint8_t> out(static_cast<size_t>(dw) * static_cast<size_t>(dh) *
                                 4u,
                             0);
    const double sx = static_cast<double>(sw) / dw;
    const double sy = static_cast<double>(sh) / dh;
    for (int dy = 0; dy < dh; ++dy) {
        int y0 = static_cast<int>(dy * sy);
        int y1 = static_cast<int>(std::ceil((dy + 1) * sy));
        y0 = std::clamp(y0, 0, sh - 1);
        y1 = std::clamp(y1, y0 + 1, sh);
        for (int dx = 0; dx < dw; ++dx) {
            int x0 = static_cast<int>(dx * sx);
            int x1 = static_cast<int>(std::ceil((dx + 1) * sx));
            x0 = std::clamp(x0, 0, sw - 1);
            x1 = std::clamp(x1, x0 + 1, sw);

            uint32_t b = 0;
            uint32_t g = 0;
            uint32_t r = 0;
            uint32_t a = 0;
            uint32_t count = 0;
            for (int y = y0; y < y1; ++y) {
                const uint8_t* row =
                    src + static_cast<std::ptrdiff_t>(y) * pitch;
                for (int x = x0; x < x1; ++x) {
                    const uint8_t* px = row + static_cast<size_t>(x) * 4u;
                    b += px[0];
                    g += px[1];
                    r += px[2];
                    a += px[3];
                    ++count;
                }
            }
            if (!count) continue;
            const uint32_t alpha = a / count;
            uint32_t outR = 0;
            uint32_t outG = 0;
            uint32_t outB = 0;
            if (alpha > 0) {
                const uint32_t rn = r / count;
                const uint32_t gn = g / count;
                const uint32_t bn = b / count;
                outR = std::min<uint32_t>(255, (rn * 255 + alpha / 2) / alpha);
                outG = std::min<uint32_t>(255, (gn * 255 + alpha / 2) / alpha);
                outB = std::min<uint32_t>(255, (bn * 255 + alpha / 2) / alpha);
            }
            uint8_t* dst = out.data() +
                           (static_cast<size_t>(dy) * dw + dx) * 4u;
            dst[0] = static_cast<uint8_t>(outR);
            dst[1] = static_cast<uint8_t>(outG);
            dst[2] = static_cast<uint8_t>(outB);
            dst[3] = static_cast<uint8_t>(alpha);
        }
    }
    return out;
}

void applySyntheticBold(uint8_t* pixels, int w, int h) {
    for (int row = 0; row < h; ++row) {
        uint8_t* p = pixels + static_cast<size_t>(row) * w;
        for (int x = 1; x < w; ++x) p[x] = std::max(p[x], p[x - 1]);
    }
}

bool isColorFace(FT_Face face) {
    return face != nullptr && FT_HAS_COLOR(face) != 0;
}

// Codepoints whose default presentation is the colour emoji. The emoji font
// also maps text codepoints such as '0', '#' and '©' (keycap bases and symbol
// fallbacks), so this decision cannot be made per face: a plain "0" must keep
// the monospace face. DejaVu Sans carries monochrome outlines for some of
// these pictographs, which is why the colour face has to win for the ranges
// below even though it sits later in the fallback chain.
bool prefersColorGlyph(uint32_t cp) {
    return cp >= 0x1F000 || (cp >= 0x2600 && cp <= 0x27BF);
}

}  // namespace

struct FontProvider::Impl {
    struct FaceEntry {
        FT_Face face = nullptr;
        bool sized = false;
        uint32_t style = 0;  // 1 = bold, 2 = italic (glyph style bits)
        bool color = false;  // FT_FACE_FLAG_COLOR (CBDT/COLR/SVG emoji)
    };

    FT_Library library = nullptr;
    std::vector<FaceEntry> faces;  // [0] is the primary metrics face
    FontSpec spec;
    double scale = 1.0;  // device pixels per logical pixel
    int cw = 0;
    int ch = 0;
    float asc = 0.0f;
    int px = 0;

#if defined(POPTERM_HAVE_HARFBUZZ)
    // One hb_font_t per FT face, created on first shape. The hb font keeps a
    // reference on the FT face (and derives its 26.6 pixel scale from the
    // face's current size), so these must be dropped before the faces.
    mutable std::map<FT_Face, hb_font_t*> hbFonts;
#endif

    ~Impl() { release(); }

    void dropShapingFonts() {
#if defined(POPTERM_HAVE_HARFBUZZ)
        for (auto& entry : hbFonts) hb_font_destroy(entry.second);
        hbFonts.clear();
#endif
    }

    void release() {
        dropShapingFonts();
        for (FaceEntry& entry : faces) {
            if (entry.face) FT_Done_Face(entry.face);
        }
        faces.clear();
        if (library) {
            FT_Done_FreeType(library);
            library = nullptr;
        }
        spec = FontSpec{};
        scale = 1.0;
        cw = 0;
        ch = 0;
        asc = 0.0f;
        px = 0;
    }

#if defined(POPTERM_HAVE_HARFBUZZ)
    // The hb font for `entry`, created lazily. Its scale is pinned to the
    // face's current pixel size, so hb_shape() positions come back in 26.6
    // device pixels; the caller divides by 64 * scale to reach logical pixels.
    hb_font_t* hbFontFor(const FaceEntry& entry) {
        if (!entry.face) return nullptr;
        const auto it = hbFonts.find(entry.face);
        if (it != hbFonts.end()) return it->second;

        hb_font_t* font = hb_ft_font_create_referenced(entry.face);
        if (!font) return nullptr;
        int emPx = static_cast<int>(entry.face->size->metrics.y_ppem);
        if (emPx <= 0) emPx = px;
        if (emPx <= 0) emPx = 16;
        hb_font_set_scale(font, emPx * 64, emPx * 64);
        hbFonts[entry.face] = font;
        return font;
    }
#endif

    // Pixel sizes work for scalable faces; bitmap-only faces (Apple Color
    // Emoji, CBDT) expose fixed strikes and must be selected instead.
    bool configureSize(FT_Face face, int sizePx) {
        if (FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(sizePx)) == 0) {
            return true;
        }
        if (face->num_fixed_sizes <= 0) return false;

        int best = 0;
        for (int i = 0; i < face->num_fixed_sizes; ++i) {
            best = i;
            if (face->available_sizes[i].height >= sizePx) break;
        }
        return FT_Select_Size(face, best) == 0;
    }

    static uint32_t styleOf(const FT_Face face) {
        uint32_t style = 0;
        if (face->style_flags & FT_STYLE_FLAG_BOLD) style |= 1u;
        if (face->style_flags & FT_STYLE_FLAG_ITALIC) style |= 2u;
        return style;
    }

    static bool isRegularInstance(const FT_Face face) {
        if (styleOf(face) != 0) return false;
        const char* name = FT_Get_Postscript_Name(face);
        return name && std::strstr(name, "Regular") != nullptr;
    }

    // Opens every face in `path` (a .ttc collection holds Regular/Bold/Italic/
    // BoldItalic) so bold text uses the designed face instead of a synthetic
    // smear. The first opened file is the metrics family; inside it a face
    // named "Regular" wins over whatever face the collection lists first.
    bool openFace(const std::string& path) {
        FT_Face first = nullptr;
        if (FT_New_Face(library, path.c_str(), 0, &first) != 0 || !first) {
            return false;
        }

        const bool isPrimaryFile = faces.empty();
        std::vector<FT_Face> opened;
        opened.push_back(first);

        const long numFaces = first->num_faces;
        for (long i = 1; i < numFaces; ++i) {
            FT_Face face = nullptr;
            if (FT_New_Face(library, path.c_str(), i, &face) == 0 && face) {
                opened.push_back(face);
            }
        }

        if (isPrimaryFile) {
            // Keep the regular instance first: it defines the cell metrics and
            // draws unstyled text.
            for (size_t i = 1; i < opened.size(); ++i) {
                if (isRegularInstance(opened[i]) &&
                    !isRegularInstance(opened[0])) {
                    std::swap(opened[0], opened[i]);
                    break;
                }
            }
        }

        for (FT_Face face : opened) {
            faces.push_back(
                FaceEntry{face, false, styleOf(face), isColorFace(face)});
        }

        // Distributions ship bold/italic as separate files (DejaVuSansMono[-Bold]
        // .ttf, LiberationMono-Regular/-Bold.ttf) rather than as collection
        // faces, so the family would otherwise be emboldened by hand.
        if (isPrimaryFile) openStyleSiblings(path);
        return true;
    }

    // Adds `dir/stem<Style><ext>` next to a single-face primary font.
    void openStyleSiblings(const std::string& path) {
        namespace fs = std::filesystem;
        const fs::path file(path);
        const std::string stem = file.stem().string();
        const std::string ext = file.extension().string();
        const fs::path dir = file.parent_path();

        std::vector<std::string> candidates;
        const size_t regular = stem.find("Regular");
        if (regular != std::string::npos) {
            for (const char* style : {"Bold", "Italic", "BoldItalic"}) {
                std::string name = stem;
                name.replace(regular, std::strlen("Regular"), style);
                candidates.push_back((dir / (name + ext)).string());
            }
        } else {
            // "X-Bold.ttf" (DejaVu) and "X Bold.ttf" (macOS supplemental).
            for (const char* style :
                 {"-Bold", " Bold", "Bold", "-Italic", " Italic", "Italic",
                  "-Oblique", " Oblique", "Oblique", "-BoldOblique",
                  " BoldOblique", "BoldOblique"}) {
                candidates.push_back((dir / (stem + style + ext)).string());
            }
        }

        uint32_t present = 0;
        for (const FaceEntry& entry : faces) present |= entry.style;

        std::error_code ec;
        for (const std::string& candidate : candidates) {
            if (!fs::is_regular_file(candidate, ec)) continue;
            FT_Face face = nullptr;
            if (FT_New_Face(library, candidate.c_str(), 0, &face) != 0 || !face) {
                continue;
            }
            const uint32_t style = styleOf(face);
            if (style == 0 || (present & style) == style) {
                FT_Done_Face(face);
                continue;
            }
            present |= style;
            faces.push_back(FaceEntry{face, false, style, isColorFace(face)});
        }
    }

    bool applySize(int sizePx, std::string* err) {
        if (faces.empty() || !faces[0].face) {
            if (err) *err = "font face is not loaded";
            return false;
        }
        if (sizePx < 1) sizePx = 1;
        FT_Face face = faces[0].face;

        // Rasterise at the device resolution; every metric below is converted
        // back to logical pixels so the grid and all draw coordinates stay in
        // one space.
        const int devicePx = std::max(1, scaleRound(sizePx, scale));
        if (!configureSize(face, devicePx)) {
            if (err) *err = "cannot set font pixel size";
            return false;
        }
        faces[0].sized = true;

        FT_Error e = FT_Load_Char(face, 'M', FT_LOAD_DEFAULT);
        if (e) {
            setFtError(err, "FT_Load_Char('M')", e);
            return false;
        }

        FT_Pos advance = face->glyph->advance.x;
        if (advance <= 0) advance = face->size->metrics.max_advance;
        // 26.6 fixed point -> logical pixels, rounded up.
        cw = static_cast<int>(
            std::ceil(static_cast<double>(advance) / 64.0 / scale));
        if (cw < 1) cw = 1;

        const double line =
            spec.lineHeight > 0.0f ? static_cast<double>(spec.lineHeight) : 1.0;
        const double span =
            (static_cast<double>(face->size->metrics.ascender) -
             static_cast<double>(face->size->metrics.descender)) /
            64.0 * line / scale;
        const int cellH = static_cast<int>(std::ceil(span));
        ch = cellH < 1 ? 1 : cellH;

        // Keep the baseline on a whole device pixel: the glyph quads are
        // positioned at `baseline - bearing`, and a fractional baseline makes
        // the sampler pick between texel rows (a soft, uneven glyph).
        const double ascentDevice =
            static_cast<double>(face->size->metrics.ascender) / 64.0;
        const double ascentOnGrid =
            std::ceil(ascentDevice < 0.0 ? 0.0 : ascentDevice);
        asc = static_cast<float>(ascentOnGrid / scale);
        px = sizePx;

        // Fallback sizing is best effort: a face that cannot hit this size
        // still contributes glyphs at its nearest strike.
        for (size_t i = 1; i < faces.size(); ++i) {
            faces[i].sized = configureSize(faces[i].face, devicePx);
        }
        // The hb fonts cache advances derived from the old pixel size.
        dropShapingFonts();
        return true;
    }

bool rasterizeIndex(FT_Face face, FT_UInt index, int maxWidthPx,
                    int maxHeightPx, bool synthesizeBold,
                    GlyphBitmap* out) const {
    if (index == 0) return false;

    if (FT_Load_Glyph(face, index, FT_LOAD_RENDER | FT_LOAD_COLOR) != 0) {
        return false;
    }

    FT_GlyphSlot slot = face->glyph;
    const FT_Bitmap& bitmap = slot->bitmap;
    if (bitmap.width == 0 || bitmap.rows == 0 || !bitmap.buffer) return false;

    const int srcW = static_cast<int>(bitmap.width);
    const int srcH = static_cast<int>(bitmap.rows);
    const int pitch = static_cast<int>(bitmap.pitch);

    // Limits arrive in logical pixels; the bitmap is in device pixels.
    const int limitW = maxWidthPx > 0 ? scaleRound(maxWidthPx, scale) : 0;
    const int limitH =
        maxHeightPx > 0 ? scaleRound(maxHeightPx, scale) : 0;

    double fit = 1.0;
    // Grid-designed glyphs (Powerline separators, box drawing) deliberately
    // overshoot their advance and line box by a pixel or two so adjacent
    // cells tile seamlessly. Only shrink genuinely oversized glyphs (a
    // full-width fallback in a narrow cell, a fixed-size emoji strike).
    constexpr double kOvershoot = 1.25;
    if (limitW > 0 && srcW > limitW * kOvershoot) {
        fit = std::min(fit, static_cast<double>(limitW) / srcW);
    }
    if (limitH > 0 && srcH > limitH * kOvershoot) {
        fit = std::min(fit, static_cast<double>(limitH) / srcH);
    }
    const int dstW = std::max(1, scaleRound(srcW, fit));
    const int dstH = std::max(1, scaleRound(srcH, fit));

    if (bitmap.pixel_mode == FT_PIXEL_MODE_GRAY) {
        out->pixels =
            resampleGray(bitmap.buffer, srcW, srcH, pitch, dstW, dstH);
        if (synthesizeBold) {
            applySyntheticBold(out->pixels.data(), dstW, dstH);
        }
    } else if (bitmap.pixel_mode == FT_PIXEL_MODE_BGRA) {
        out->rgba = resampleBGRA(bitmap.buffer, srcW, srcH, pitch, dstW, dstH);
        out->color = true;
    } else if (bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
        std::vector<uint8_t> mono(
            static_cast<size_t>(srcW) * static_cast<size_t>(srcH), 0);
        for (int y = 0; y < srcH; ++y) {
            const uint8_t* row =
                bitmap.buffer + static_cast<std::ptrdiff_t>(y) * pitch;
            for (int x = 0; x < srcW; ++x) {
                const bool on = (row[x >> 3] >> (7 - (x & 7))) & 1;
                mono[static_cast<size_t>(y) * srcW + x] = on ? 255 : 0;
            }
        }
        out->pixels = resampleGray(mono.data(), srcW, srcH, srcW, dstW, dstH);
        if (synthesizeBold) {
            applySyntheticBold(out->pixels.data(), dstW, dstH);
        }
    } else {
        return false;  // unsupported format
    }

    out->w = dstW;
    out->h = dstH;
    out->bearingX = scaleRound(slot->bitmap_left, fit);
    out->bearingY = scaleRound(slot->bitmap_top, fit);
    out->advance =
        scaleRound(static_cast<int>((slot->advance.x + 32) >> 6), fit);
    return true;
}

bool rasterizeFace(FT_Face face, uint32_t cp, int maxWidthPx, int maxHeightPx,
                   bool synthesizeBold, GlyphBitmap* out) const {
    return rasterizeIndex(face, FT_Get_Char_Index(face, static_cast<FT_ULong>(cp)),
                          maxWidthPx, maxHeightPx, synthesizeBold, out);
}

    const FaceEntry* faceFor(uint32_t cp) const {
        // Emoji first: DejaVu Sans has monochrome outlines for 😀 and friends
        // and sits before the colour face in the Linux fallback chain.
        if (prefersColorGlyph(cp)) {
            for (const FaceEntry& entry : faces) {
                if (entry.color &&
                    FT_Get_Char_Index(entry.face, static_cast<FT_ULong>(cp)) !=
                        0) {
                    return &entry;
                }
            }
        }
        for (const FaceEntry& entry : faces) {
            if (FT_Get_Char_Index(entry.face, static_cast<FT_ULong>(cp)) != 0) {
                return &entry;
            }
        }
        return nullptr;
    }

    // The face rasterize() resolves `cp` to with `style`: an exact style match
    // first, otherwise any face that has the glyph (drawn emboldened by hand
    // when bold was requested). Shaping and glyph-index rasterisation both go
    // through this, so a glyph id always lands on the face that shaped it.
    const FaceEntry* styleFace(uint32_t cp, uint32_t style) const {
        // A colour emoji has no bold/italic faces: for emoji codepoints the
        // colour face wins and the caller synthesises the style.
        if (prefersColorGlyph(cp)) {
            for (const FaceEntry& entry : faces) {
                if (entry.color &&
                    FT_Get_Char_Index(entry.face, static_cast<FT_ULong>(cp)) !=
                        0) {
                    return &entry;
                }
            }
        }
        const FaceEntry* fallback = nullptr;
        for (const FaceEntry& entry : faces) {
            if (!entry.face) continue;
            if (FT_Get_Char_Index(entry.face, static_cast<FT_ULong>(cp)) == 0) {
                continue;
            }
            if ((entry.style & 3u) == (style & 3u)) return &entry;
            if (!fallback) fallback = &entry;
        }
        return fallback;
    }
};

FontProvider::FontProvider() : impl_(std::make_unique<Impl>()) {}

FontProvider::~FontProvider() = default;

Result<void> FontProvider::init(const FontSpec& spec) {
    if (!impl_) impl_ = std::make_unique<Impl>();
    shutdown();
    impl_->spec = spec;
    if (impl_->spec.px < 1) impl_->spec.px = 14;
    impl_->scale = spec.rasterScale > 0.0f ? spec.rasterScale : 1.0;
    impl_->spec.rasterScale = static_cast<float>(impl_->scale);

    FT_Error e = FT_Init_FreeType(&impl_->library);
    if (e) {
        std::string error;
        setFtError(&error, "FT_Init_FreeType", e);
        return fail(std::move(error));
    }

    bool opened = false;
    if (!spec.path.empty()) {
        opened = impl_->openFace(spec.path);
    } else {
        for (const char* path : kDefaultFontPaths) {
            if (impl_->openFace(path)) {
                opened = true;
                break;
            }
        }
    }

    if (!opened) {
        impl_->release();
        if (!spec.path.empty()) {
            return fail("cannot open font: " + spec.path);
        }
        return fail("no usable system monospace font found");
    }

    // Fallback chain: explicit paths win, otherwise Nerd Fonts (for the icons
    // shells print) followed by the platform CJK/symbol/emoji fonts.
    const std::vector<std::string> explicitFallbacks = spec.fallbackPaths;
    if (!explicitFallbacks.empty()) {
        for (const std::string& path : explicitFallbacks) {
            impl_->openFace(path);
        }
    } else {
        const std::vector<std::string> nerdFonts = discoverNerdFonts();
        for (const std::string& path : nerdFonts) {
            impl_->openFace(path);
        }
        for (const char* path : kFallbackFontPaths) {
            impl_->openFace(path);
        }
        if (!nerdFonts.empty()) {
            logInfo("font: %zu Nerd Font fallback(s), first %s",
                    nerdFonts.size(), nerdFonts.front().c_str());
        }
    }

    std::string error;
    if (!impl_->applySize(impl_->spec.px, &error)) {
        impl_->release();
        return fail(std::move(error));
    }

    const char* faceName = nullptr;
    if (!impl_->faces.empty() && impl_->faces[0].face) {
        faceName = FT_Get_Postscript_Name(impl_->faces[0].face);
    }
    size_t boldFaces = 0;
    size_t italicFaces = 0;
    for (const Impl::FaceEntry& entry : impl_->faces) {
        if (entry.style & 1u) ++boldFaces;
        if (entry.style & 2u) ++italicFaces;
    }
    logInfo("font: %s at %dpx -> cell %dx%d, ascent %.1f "
            "(raster %.2fx, %zu faces, %zu bold, %zu italic)",
            faceName ? faceName : "unknown", impl_->px, impl_->cw, impl_->ch,
            static_cast<double>(impl_->asc), impl_->scale, impl_->faces.size(),
            boldFaces, italicFaces);
    return {};
}

void FontProvider::shutdown() {
    if (impl_) impl_->release();
}

Result<void> FontProvider::setSize(int px) {
    if (!impl_ || impl_->faces.empty()) {
        return fail("font provider is not initialised");
    }
    std::string error;
    if (!impl_->applySize(px, &error)) return fail(std::move(error));
    return {};
}

int FontProvider::cellWidth() const { return impl_ ? impl_->cw : 0; }

int FontProvider::cellHeight() const { return impl_ ? impl_->ch : 0; }

float FontProvider::ascent() const { return impl_ ? impl_->asc : 0.0f; }

int FontProvider::pxSize() const { return impl_ ? impl_->px : 0; }

bool FontProvider::hasGlyph(uint32_t cp) const {
    return impl_ && impl_->faceFor(cp) != nullptr;
}

uint32_t FontProvider::glyphIndex(uint32_t cp) const {
    if (!impl_ || impl_->faces.empty()) return 0;
    return static_cast<uint32_t>(
        FT_Get_Char_Index(impl_->faces[0].face, static_cast<FT_ULong>(cp)));
}

bool FontProvider::rasterize(uint32_t cp, uint32_t style, int maxWidthPx,
                             int maxHeightPx, GlyphBitmap* out) const {
    if (!out) return false;
    *out = GlyphBitmap{};
    if (!impl_ || impl_->faces.empty()) return false;

    // Colour emoji first for emoji codepoints: DejaVu Sans has monochrome
    // outlines for some pictographs and would otherwise shadow the colour
    // glyph when it comes earlier in the fallback chain.
    if (prefersColorGlyph(cp)) {
        for (const Impl::FaceEntry& entry : impl_->faces) {
            if (!entry.face || !entry.color) continue;
            const bool synthesizeBold = (style & 1u) && !(entry.style & 1u);
            if (impl_->rasterizeFace(entry.face, cp, maxWidthPx, maxHeightPx,
                                     synthesizeBold, out)) {
                return true;
            }
        }
    }

    // Two passes: an exact style match first (the bold face of a .ttc renders
    // bold properly), then any face that has the glyph, emboldened by hand.
    for (int pass = 0; pass < 2; ++pass) {
        for (const Impl::FaceEntry& entry : impl_->faces) {
            if (!entry.face) continue;
            const uint32_t entryStyle = entry.style & 3u;
            if (pass == 0 && entryStyle != (style & 3u)) continue;
            if (pass == 1 && entryStyle == (style & 3u)) continue;

            const bool synthesizeBold = (style & 1u) && !(entryStyle & 1u);
            if (impl_->rasterizeFace(entry.face, cp, maxWidthPx,
                                     maxHeightPx, synthesizeBold, out)) {
                return true;
            }
        }
    }
    *out = GlyphBitmap{};
    return false;
}

bool FontProvider::rasterizeGlyphIndex(uint32_t baseCp, uint32_t glyph,
                                       uint32_t style, int maxWidthPx,
                                       int maxHeightPx, GlyphBitmap* out) const {
    if (!out) return false;
    *out = GlyphBitmap{};
    if (!impl_ || impl_->faces.empty() || glyph == 0) return false;

    const Impl::FaceEntry* entry = impl_->styleFace(baseCp, style);
    if (!entry || !entry->face) return false;
    const bool synthesizeBold = (style & 1u) && !(entry->style & 1u);
    return impl_->rasterizeIndex(entry->face, static_cast<FT_UInt>(glyph),
                                 maxWidthPx, maxHeightPx, synthesizeBold, out);
}

bool FontProvider::shapeCluster(std::span<const uint32_t> cps, uint32_t style,
                                std::vector<ShapedGlyph>* out) const {
    if (!out) return false;
    out->clear();
#if !defined(POPTERM_HAVE_HARFBUZZ)
    (void)cps;
    (void)style;
    return false;
#else
    if (!impl_ || impl_->faces.empty() || cps.empty()) return false;
    Impl& d = *impl_;
    const Impl::FaceEntry* entry = d.styleFace(cps[0], style);
    if (!entry) return false;
    hb_font_t* font = d.hbFontFor(*entry);
    if (!font) return false;

    hb_buffer_t* buffer = hb_buffer_create();
    if (!buffer) return false;
    hb_buffer_add_codepoints(buffer, cps.data(), static_cast<int>(cps.size()),
                             0, -1);
    // Script, language and direction from the codepoints: a cluster cell has
    // no run context to inherit, and guessing is what a single-cell shaper
    // can do without bidi/run-level information.
    hb_buffer_guess_segment_properties(buffer);
    hb_shape(font, buffer, nullptr, 0);

    unsigned int count = 0;
    const hb_glyph_info_t* info = hb_buffer_get_glyph_infos(buffer, &count);
    const hb_glyph_position_t* pos =
        hb_buffer_get_glyph_positions(buffer, &count);
    if (!info || !pos) {
        hb_buffer_destroy(buffer);
        return false;
    }

    // hb-ft reports positions in 26.6 device pixels (the hb font scale is
    // pinned to the FT face's pixel size); divide out the raster scale to
    // reach the logical-pixel space every draw call works in.
    const float toLogical =
        1.0f / (64.0f * static_cast<float>(d.scale > 0.0 ? d.scale : 1.0));
    bool anyGlyph = false;
    out->reserve(count);
    for (unsigned int i = 0; i < count; ++i) {
        ShapedGlyph shaped;
        shaped.glyph = info[i].codepoint;
        shaped.xOffset = static_cast<float>(pos[i].x_offset) * toLogical;
        shaped.yOffset = static_cast<float>(pos[i].y_offset) * toLogical;
        shaped.xAdvance = static_cast<float>(pos[i].x_advance) * toLogical;
        shaped.yAdvance = static_cast<float>(pos[i].y_advance) * toLogical;
        if (shaped.glyph != 0) anyGlyph = true;
        out->push_back(shaped);
    }
    hb_buffer_destroy(buffer);

    // An all-notdef result (the face simply has none of the codepoints) is a
    // failed shape: layering through the fallback chain draws something.
    if (!anyGlyph) {
        out->clear();
        return false;
    }
    return true;
#endif
}

bool FontProvider::shapingAvailable() {
#if defined(POPTERM_HAVE_HARFBUZZ)
    return true;
#else
    return false;
#endif
}

}  // namespace pt
