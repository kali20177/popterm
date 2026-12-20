// FreeType-backed font provider: a primary monospace face for metrics plus a
// lazily loaded fallback chain (CJK, symbols, colour emoji, Nerd Fonts) looked
// up per codepoint. Font files are read-only mapped once and shared by every
// face opened from them.
#include <ft2build.h>
#include FT_FREETYPE_H

#if defined(POPTERM_HAVE_HARFBUZZ)
#include <hb-ft.h>
#include <hb.h>
#endif


#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/Locale.h"
#include "core/Log.h"
#include "core/MappedFile.h"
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
// only mapped and touched when an emoji is actually drawn.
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

std::string lowerAscii(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(
            std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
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

std::string faceName(FT_Face face) {
    if (!face) return "unknown";
    if (const char* ps = FT_Get_Postscript_Name(face)) return ps;
    if (face->family_name) return face->family_name;
    return "unknown";
}

bool faceHasGlyph(FT_Face face, uint32_t cp) {
    return face != nullptr &&
           FT_Get_Char_Index(face, static_cast<FT_ULong>(cp)) != 0;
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

// CJK ideographs, kana, Hangul and their compatibility forms: codepoints where
// a collection's other language faces are worth probing after its preferred
// face misses.
bool isCjkCodepoint(uint32_t cp) {
    return (cp >= 0x2E80 && cp <= 0x9FFF) ||
           (cp >= 0xAC00 && cp <= 0xD7AF) ||
           (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0x20000 && cp <= 0x3FFFF);
}

bool faceMatchesChinese(FT_Face face) {
    if (!face || !face->family_name) return false;
    const std::string family = lowerAscii(face->family_name);
    std::string token;
    auto matches = [](const std::string& word) {
        return word == "sc" || word == "gb" || word == "cn" ||
               word == "hans" || word == "simplified";
    };
    for (size_t i = 0; i <= family.size(); ++i) {
        const char c = i < family.size() ? family[i] : ' ';
        if (std::isalnum(static_cast<unsigned char>(c))) {
            token.push_back(c);
        } else if (!token.empty()) {
            if (matches(token)) return true;
            token.clear();
        }
    }
    return false;
}

bool pathLooksLikeColorFont(const std::string& path) {
    const std::string lower = lowerAscii(path);
    return lower.find("emoji") != std::string::npos ||
           lower.find("color") != std::string::npos;
}

// A read-only private mapping of one font file. Shared by every face opened
// from the same path; the mapping outlives the faces that use it.
struct FontMapping {
    MappedFile file;
};

bool openFontMapping(const std::string& path,
                     std::shared_ptr<FontMapping>* out) {
    if (!out) return false;
    out->reset();
    auto opened = MappedFile::open(path);
    if (!opened) return false;
    auto mapping = std::make_shared<FontMapping>();
    mapping->file = std::move(*opened);
    *out = std::move(mapping);
    return true;
}

// Candidate sibling style files next to a single-face primary font:
// "X-Regular.ttf" -> X-Bold.ttf, X-Italic.ttf, X-BoldItalic.ttf; otherwise
// try the common "-Bold" / " Bold" suffixes.
std::vector<std::string> styleSiblingCandidates(const std::string& path) {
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
    return candidates;
}

}  // namespace

struct FontProvider::Impl {
    struct FaceEntry {
        FT_Face face = nullptr;
        int index = 0;
        uint32_t style = 0;  // 1 = bold, 2 = italic (glyph style bits)
        bool color = false;  // FT_FACE_FLAG_COLOR (CBDT/COLR/SVG emoji)
    };

    // One font file and the faces opened from it so far. A collection keeps
    // only its preferred face loaded initially; other faces join lazily.
    struct FontGroup {
        std::string path;
        bool explicitPath = false;
        bool mappingTried = false;
        bool unavailableLogged = false;
        long faceCount = -1;
        int preferredIndex = -1;
        int nextProbeIndex = 0;
        std::shared_ptr<FontMapping> mapping;
        std::vector<FaceEntry> faces;
    };

    FT_Library library = nullptr;
    FontGroup primary;
    std::vector<FontGroup> primaryStyleGroups;
    std::vector<FontGroup> nerdGroups;
    std::vector<FontGroup> fallbackGroups;
    std::unordered_map<std::string, std::shared_ptr<FontMapping>> mappings;
    std::vector<std::string> primaryStyleCandidates;
    std::unordered_set<std::string> primaryStyleTried;
    std::array<bool, 4> primaryStyleScanned{};
    std::unordered_set<uint32_t> missingGlyphCps;
    bool explicitFallback = false;
    bool nerdDiscovered = false;
    std::string cjkFaceName;
    UiLanguage language = UiLanguage::English;

    FontSpec spec;
    double scale = 1.0;  // device pixels per logical pixel
    int devicePx = 0;
    int cw = 0;
    int ch = 0;
    float asc = 0.0f;
    int px = 0;

#if defined(POPTERM_HAVE_HARFBUZZ)
    // One hb_font_t per FT face, created on first shape. The hb font keeps a
    // reference on the FT face (and derives its 26.6 pixel scale from the
    // face's current size), so these must be dropped before the faces.
    std::map<FT_Face, hb_font_t*> hbFonts;
#endif

    ~Impl() { release(); }

    void dropShapingFonts() {
#if defined(POPTERM_HAVE_HARFBUZZ)
        for (auto& entry : hbFonts) hb_font_destroy(entry.second);
        hbFonts.clear();
#endif
    }

    void releaseGroup(FontGroup& group) {
        for (FaceEntry& entry : group.faces) {
            if (entry.face) FT_Done_Face(entry.face);
        }
        group.faces.clear();
        group.mapping.reset();
        group.path.clear();
        group.explicitPath = false;
        group.mappingTried = false;
        group.unavailableLogged = false;
        group.faceCount = -1;
        group.preferredIndex = -1;
        group.nextProbeIndex = 0;
    }

    void release() {
        dropShapingFonts();
        releaseGroup(primary);
        for (FontGroup& group : primaryStyleGroups) releaseGroup(group);
        for (FontGroup& group : nerdGroups) releaseGroup(group);
        for (FontGroup& group : fallbackGroups) releaseGroup(group);
        primaryStyleGroups.clear();
        nerdGroups.clear();
        fallbackGroups.clear();
        mappings.clear();
        primaryStyleCandidates.clear();
        primaryStyleTried.clear();
        primaryStyleScanned.fill(false);
        missingGlyphCps.clear();
        explicitFallback = false;
        nerdDiscovered = false;
        cjkFaceName.clear();
        if (library) {
            FT_Done_FreeType(library);
            library = nullptr;
        }
        spec = FontSpec{};
        scale = 1.0;
        devicePx = 0;
        cw = 0;
        ch = 0;
        asc = 0.0f;
        px = 0;
        language = UiLanguage::English;
    }

    bool ensureMapping(FontGroup& group) {
        if (group.mapping) return true;
        if (group.mappingTried) return false;
        group.mappingTried = true;
        const auto found = mappings.find(group.path);
        if (found != mappings.end()) {
            group.mapping = found->second;
            return true;
        }
        std::shared_ptr<FontMapping> mapping;
        if (!openFontMapping(group.path, &mapping)) {
            if (group.explicitPath) {
                if (!group.unavailableLogged) {
                    group.unavailableLogged = true;
                    logWarn("font: fallback font {} unavailable; skipping",
                            group.path.c_str());
                }
            } else {
                logDebug("font: cannot map font file {}", group.path.c_str());
            }
            return false;
        }
        logDebug("font: mapped {} ({} bytes)", group.path.c_str(),
                 mapping->file.size());
        mappings.emplace(group.path, mapping);
        group.mapping = std::move(mapping);
        return true;
    }

    FT_Face createFace(FontGroup& group, int index) {
        if (!ensureMapping(group)) return nullptr;
        FT_Face face = nullptr;
        const FT_Error error = FT_New_Memory_Face(
            library,
            static_cast<const FT_Byte*>(group.mapping->file.data()),
            static_cast<FT_Long>(group.mapping->file.size()), index, &face);
        if (error != 0 || !face) {
            logDebug("font: cannot open face {} from {} (FreeType error {})",
                     index, group.path.c_str(), static_cast<int>(error));
            return nullptr;
        }
        group.faceCount =
            face->num_faces > 0 ? static_cast<long>(face->num_faces) : 1;
        return face;
    }

    static uint32_t styleOf(FT_Face face) {
        uint32_t style = 0;
        if (face->style_flags & FT_STYLE_FLAG_BOLD) style |= 1u;
        if (face->style_flags & FT_STYLE_FLAG_ITALIC) style |= 2u;
        return style;
    }

    static bool isRegularInstance(FT_Face face) {
        if (styleOf(face) != 0) return false;
        const char* name = FT_Get_Postscript_Name(face);
        return name && std::strstr(name, "Regular") != nullptr;
    }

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

    int localRank(const FontGroup& group, int index) const {
        return index == group.preferredIndex ? -1 : index;
    }

    void addFace(FontGroup& group, FT_Face face, int index) {
        if (!face) return;
        if (devicePx > 0) {
            // Best effort: a face that cannot hit this size still contributes
            // glyphs at its nearest strike.
            configureSize(face, devicePx);
        }
        FaceEntry entry;
        entry.face = face;
        entry.index = index;
        entry.style = styleOf(face);
        entry.color = isColorFace(face);
        auto it = std::upper_bound(
            group.faces.begin(), group.faces.end(), entry,
            [&](const FaceEntry& lhs, const FaceEntry& rhs) {
                return localRank(group, lhs.index) <
                       localRank(group, rhs.index);
            });
        const char* name = FT_Get_Postscript_Name(face);
        group.faces.insert(it, entry);
        logDebug("font: loaded face {} '{}' from {}", index,
                 name ? name
                      : (face->family_name ? face->family_name : "unknown"),
                 group.path.c_str());
    }

    bool hasFaceIndex(const FontGroup& group, int index) const {
        for (const FaceEntry& entry : group.faces) {
            if (entry.index == index) return true;
        }
        return false;
    }

    // Opens the regular face of the primary font (or the first usable face if
    // no Regular instance exists). A collection's style faces stay unopened.
    bool openPrimaryPath(const std::string& path) {
        releaseGroup(primary);
        primary.path = path;

        FT_Face first = createFace(primary, 0);
        if (!first) {
            releaseGroup(primary);
            return false;
        }
        if (isRegularInstance(first) || primary.faceCount <= 1) {
            primary.preferredIndex = 0;
            addFace(primary, first, 0);
            return true;
        }

        FT_Face chosen = nullptr;
        int chosenIndex = -1;
        FT_Face fallback = first;
        int fallbackIndex = 0;
        bool fallbackPlain = styleOf(first) == 0;
        for (long i = 1; i < primary.faceCount; ++i) {
            FT_Face face = createFace(primary, static_cast<int>(i));
            if (!face) continue;
            if (isRegularInstance(face)) {
                chosen = face;
                chosenIndex = static_cast<int>(i);
                break;
            }
            const bool plain = styleOf(face) == 0;
            if (plain && !fallbackPlain) {
                FT_Done_Face(fallback);
                fallback = face;
                fallbackIndex = static_cast<int>(i);
                fallbackPlain = true;
            } else {
                FT_Done_Face(face);
            }
        }
        if (chosen) {
            FT_Done_Face(fallback);
            primary.preferredIndex = chosenIndex;
            addFace(primary, chosen, chosenIndex);
        } else {
            primary.preferredIndex = fallbackIndex;
            addFace(primary, fallback, fallbackIndex);
        }
        return true;
    }

    void configureFallbackSources(
        const std::vector<std::string>& explicitPaths) {
        for (FontGroup& group : fallbackGroups) {
            // Nothing should be loaded yet, but release cleanly if so.
            releaseGroup(group);
        }
        fallbackGroups.clear();
        explicitFallback = !explicitPaths.empty();

        std::unordered_set<std::string> seen;
        auto addPath = [&](const std::string& path, bool explicitSource) {
            if (path.empty() || !seen.insert(path).second) return;
            if (explicitSource) {
                std::error_code ec;
                if (!std::filesystem::is_regular_file(path, ec) || ec) {
                    logWarn("font: fallback font {} not found; skipping",
                            path.c_str());
                    return;
                }
            }
            FontGroup group;
            group.path = path;
            group.explicitPath = explicitSource;
            fallbackGroups.push_back(std::move(group));
        };

        if (explicitFallback) {
            for (const std::string& path : explicitPaths) {
                addPath(path, true);
            }
        } else {
            for (const char* path : kFallbackFontPaths) {
                addPath(path, false);
            }
        }
    }

    bool faceIsCjk(FT_Face face) const {
        return faceHasGlyph(face, 0x4E2Du);  // 中
    }

    // Opens only the language-preferred face of a candidate CJK collection (or
    // single-face font), keeping the mapping shared with future faces.
    bool preloadCjkGroup(FontGroup& group, UiLanguage wanted) {
        if (!group.faces.empty()) return false;
        FT_Face first = createFace(group, 0);
        if (!first) return false;
        if (!faceIsCjk(first)) {
            FT_Done_Face(first);
            return false;
        }

        const long count = group.faceCount > 0 ? group.faceCount : 1;
        FT_Face chosen = nullptr;
        int chosenIndex = -1;
        FT_Face matchFallback = nullptr;
        int matchFallbackIndex = -1;
        FT_Face firstCjk = nullptr;
        int firstCjkIndex = -1;

        for (long i = 0; i < count; ++i) {
            FT_Face face =
                (i == 0) ? first : createFace(group, static_cast<int>(i));
            if (!face) continue;
            const bool cjk = (i == 0) ? true : faceIsCjk(face);
            if (!cjk) {
                FT_Done_Face(face);
                continue;
            }
            const bool plain = styleOf(face) == 0;
            const bool matched =
                wanted == UiLanguage::Chinese && faceMatchesChinese(face);
            if ((wanted == UiLanguage::Chinese && matched && plain) ||
                (wanted != UiLanguage::Chinese && plain)) {
                chosen = face;
                chosenIndex = static_cast<int>(i);
                break;
            }
            if (wanted == UiLanguage::Chinese && matched && !matchFallback) {
                matchFallback = face;
                matchFallbackIndex = static_cast<int>(i);
                continue;
            }
            if (!firstCjk || (plain && styleOf(firstCjk) != 0)) {
                if (firstCjk) FT_Done_Face(firstCjk);
                firstCjk = face;
                firstCjkIndex = static_cast<int>(i);
            } else {
                FT_Done_Face(face);
            }
        }

        if (!chosen) {
            if (matchFallback) {
                chosen = matchFallback;
                chosenIndex = matchFallbackIndex;
                matchFallback = nullptr;
            } else if (firstCjk) {
                chosen = firstCjk;
                chosenIndex = firstCjkIndex;
                firstCjk = nullptr;
            }
        }
        if (matchFallback && matchFallback != chosen) {
            FT_Done_Face(matchFallback);
        }
        if (firstCjk && firstCjk != chosen) FT_Done_Face(firstCjk);
        if (!chosen) return false;

        group.preferredIndex = chosenIndex;
        const char* family = chosen->family_name;
        cjkFaceName = family ? family : faceName(chosen);
        addFace(group, chosen, chosenIndex);
        return true;
    }

    void preloadCjkFace() {
        for (FontGroup& group : fallbackGroups) {
            if (preloadCjkGroup(group, language)) break;
        }
    }

    bool hasPrimaryStyle(uint32_t style) const {
        for (const FaceEntry& entry : primary.faces) {
            if ((entry.style & 3u) == style) return true;
        }
        for (const FontGroup& group : primaryStyleGroups) {
            for (const FaceEntry& entry : group.faces) {
                if ((entry.style & 3u) == style) return true;
            }
        }
        return false;
    }

    void loadPrimaryStyleSiblings(uint32_t style) {
        if (primaryStyleCandidates.empty()) {
            primaryStyleCandidates = styleSiblingCandidates(primary.path);
        }
        namespace fs = std::filesystem;
        for (const std::string& candidate : primaryStyleCandidates) {
            if (!primaryStyleTried.insert(candidate).second) continue;
            std::error_code ec;
            if (!fs::is_regular_file(candidate, ec) || ec) continue;

            FontGroup group;
            group.path = candidate;
            // Primary style siblings belong to the primary family; do not log
            // them as explicit configured fallbacks if missing.
            FT_Face face = createFace(group, 0);
            if (!face) continue;
            const uint32_t styleBits = styleOf(face);
            if (styleBits == 0) {
                FT_Done_Face(face);
                continue;
            }
            if (styleBits == style) {
                group.faceCount = 1;
                group.preferredIndex = 0;
                addFace(group, face, 0);
                primaryStyleGroups.push_back(std::move(group));
                break;
            }
            if (hasPrimaryStyle(styleBits)) {
                FT_Done_Face(face);
                continue;
            }
            group.faceCount = 1;
            group.preferredIndex = 0;
            addFace(group, face, 0);
            primaryStyleGroups.push_back(std::move(group));
        }
    }

    void ensurePrimaryStyle(uint32_t style) {
        style &= 3u;
        if (style == 0 || primaryStyleScanned[style]) return;
        primaryStyleScanned[style] = true;
        if (hasPrimaryStyle(style)) return;
        if (primary.faces.empty()) return;

        if (primary.faceCount > 1) {
            for (long i = primary.nextProbeIndex; i < primary.faceCount; ++i) {
                primary.nextProbeIndex = static_cast<int>(i) + 1;
                if (hasFaceIndex(primary, static_cast<int>(i))) continue;
                FT_Face face = createFace(primary, static_cast<int>(i));
                if (!face) continue;
                const uint32_t faceStyle = styleOf(face) & 3u;
                if (faceStyle == style) {
                    addFace(primary, face, static_cast<int>(i));
                    break;
                }
                if (faceStyle != 0) {
                    addFace(primary, face, static_cast<int>(i));
                } else {
                    FT_Done_Face(face);
                }
            }
            if (hasPrimaryStyle(style)) return;
        }
        if (primary.faceCount <= 1) {
            loadPrimaryStyleSiblings(style);
        }
    }

    bool loadedGroupHasGlyph(const FontGroup& group, uint32_t cp) const {
        for (const FaceEntry& entry : group.faces) {
            if (entry.face && faceHasGlyph(entry.face, cp)) return true;
        }
        return false;
    }

    const FaceEntry* loadedFaceFor(uint32_t cp, bool colorOnly) {
        const FaceEntry* found = nullptr;
        auto visit = [&](FontGroup& group) -> bool {
            for (const FaceEntry& entry : group.faces) {
                if (!entry.face) continue;
                if (colorOnly && !entry.color) continue;
                if (faceHasGlyph(entry.face, cp)) {
                    found = &entry;
                    return true;
                }
            }
            return false;
        };
        if (visit(primary)) return found;
        for (FontGroup& group : primaryStyleGroups) {
            if (visit(group)) return found;
        }
        for (FontGroup& group : nerdGroups) {
            if (visit(group)) return found;
        }
        for (FontGroup& group : fallbackGroups) {
            if (visit(group)) return found;
        }
        return nullptr;
    }

    bool tryGroupColor(FontGroup& group, uint32_t cp) {
        if (!group.faces.empty()) return false;
        const int index = group.preferredIndex >= 0 ? group.preferredIndex : 0;
        FT_Face face = createFace(group, index);
        if (!face) return false;
        const bool matches = isColorFace(face) && faceHasGlyph(face, cp);
        addFace(group, face, index);
        return matches;
    }

    bool tryColorGroups(bool likelyColorOnly, uint32_t cp) {
        auto shouldTry = [&](const FontGroup& group) {
            if (!group.faces.empty()) return false;
            return !likelyColorOnly || pathLooksLikeColorFont(group.path);
        };
        auto tryLists = [&]() -> bool {
            if (shouldTry(primary) && tryGroupColor(primary, cp)) return true;
            for (FontGroup& group : primaryStyleGroups) {
                if (shouldTry(group) && tryGroupColor(group, cp)) return true;
            }
            for (FontGroup& group : nerdGroups) {
                if (shouldTry(group) && tryGroupColor(group, cp)) return true;
            }
            for (FontGroup& group : fallbackGroups) {
                if (shouldTry(group) && tryGroupColor(group, cp)) return true;
            }
            return false;
        };
        return tryLists();
    }

    bool openColorCandidates(uint32_t cp) {
        // Prefer files whose name says emoji/color so a colour lookup does not
        // load the ordinary symbol fonts first.
        if (tryColorGroups(true, cp)) return true;
        return tryColorGroups(false, cp);
    }

    bool tryGroupNormal(FontGroup& group, uint32_t cp) {
        auto openAndCheck = [&](int index) -> bool {
            FT_Face face = createFace(group, index);
            if (!face) return false;
            const bool matches = faceHasGlyph(face, cp);
            addFace(group, face, index);
            return matches;
        };

        if (group.faces.empty()) {
            const int index =
                group.preferredIndex >= 0 ? group.preferredIndex : 0;
            if (openAndCheck(index)) return true;
        }
        if (!isCjkCodepoint(cp) || group.faceCount <= 1) return false;
        if (static_cast<long>(group.faces.size()) >= group.faceCount) {
            return false;
        }
        for (long index = 0; index < group.faceCount; ++index) {
            if (hasFaceIndex(group, static_cast<int>(index))) continue;
            if (openAndCheck(static_cast<int>(index))) return true;
        }
        return false;
    }

    void discoverNerdFontsOnce() {
        if (nerdDiscovered) return;
        nerdDiscovered = true;
        const std::vector<std::string> paths = discoverNerdFonts();
        for (const std::string& path : paths) {
            FontGroup group;
            group.path = path;
            nerdGroups.push_back(std::move(group));
        }
        if (!paths.empty()) {
            logInfo("font: {} Nerd Font fallback(s), first {}",
                    paths.size(), paths.front().c_str());
        }
    }

    bool openNormalCandidates(uint32_t cp) {
        if (!explicitFallback && !nerdDiscovered) discoverNerdFontsOnce();
        if (tryGroupNormal(primary, cp)) return true;
        for (FontGroup& group : primaryStyleGroups) {
            if (tryGroupNormal(group, cp)) return true;
        }
        for (FontGroup& group : nerdGroups) {
            if (tryGroupNormal(group, cp)) return true;
        }
        for (FontGroup& group : fallbackGroups) {
            if (tryGroupNormal(group, cp)) return true;
        }
        return false;
    }

    void noteMissingGlyph(uint32_t cp) {
        if (missingGlyphCps.size() >= 16) return;
        if (!missingGlyphCps.insert(cp).second) return;
        logWarn("font: missing glyph U+{:04X}: no face in the fallback chain "
                "provides it",
                cp);
    }

    // When a loaded face already provides `cp`, still probe any known
    // higher-priority groups that were skipped by lazy loading. Nerd Font
    // discovery itself stays deferred: the docs promise a directory scan
    // only when no loaded face has the glyph.
    bool probeEarlierNormalGroups(uint32_t cp) {
        auto probe = [&](FontGroup& group) -> bool {
            if (loadedGroupHasGlyph(group, cp)) return true;
            if (group.faces.empty()) return tryGroupNormal(group, cp);
            return isCjkCodepoint(cp) && tryGroupNormal(group, cp);
        };
        if (probe(primary)) return true;
        for (FontGroup& group : primaryStyleGroups) {
            if (probe(group)) return true;
        }
        if (nerdDiscovered) {
            for (FontGroup& group : nerdGroups) {
                if (probe(group)) return true;
            }
        }
        for (FontGroup& group : fallbackGroups) {
            if (probe(group)) return true;
        }
        return false;
    }

    void ensureGlyphCandidate(uint32_t cp) {
        if (prefersColorGlyph(cp)) {
            if (loadedFaceFor(cp, true) != nullptr) return;
            if (openColorCandidates(cp)) return;
            if (loadedFaceFor(cp, false) != nullptr) {
                if (probeEarlierNormalGroups(cp)) return;
                return;
            }
        } else if (loadedFaceFor(cp, false) != nullptr) {
            if (probeEarlierNormalGroups(cp)) return;
            return;
        }
        if (openNormalCandidates(cp)) return;
        noteMissingGlyph(cp);
    }

    const FaceEntry* faceFor(uint32_t cp) {
        ensureGlyphCandidate(cp);
        if (prefersColorGlyph(cp)) {
            if (const FaceEntry* color = loadedFaceFor(cp, true)) {
                return color;
            }
        }
        return loadedFaceFor(cp, false);
    }

    const FaceEntry* styleFace(uint32_t cp, uint32_t style) {
        ensurePrimaryStyle(style);
        ensureGlyphCandidate(cp);
        if (prefersColorGlyph(cp)) {
            if (const FaceEntry* color = loadedFaceFor(cp, true)) {
                return color;
            }
        }
        const FaceEntry* fallback = nullptr;
        const FaceEntry* found = nullptr;
        auto visit = [&](FontGroup& group) -> bool {
            for (const FaceEntry& entry : group.faces) {
                if (!entry.face || !faceHasGlyph(entry.face, cp)) continue;
                if ((entry.style & 3u) == (style & 3u)) {
                    found = &entry;
                    return true;
                }
                if (!fallback) fallback = &entry;
            }
            return false;
        };
        if (visit(primary)) return found;
        for (FontGroup& group : primaryStyleGroups) {
            if (visit(group)) return found;
        }
        for (FontGroup& group : nerdGroups) {
            if (visit(group)) return found;
        }
        for (FontGroup& group : fallbackGroups) {
            if (visit(group)) return found;
        }
        return found ? found : fallback;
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

    template <typename Fn>
    bool forEachFace(Fn&& fn) {
        auto visitGroup = [&](FontGroup& group) -> bool {
            for (const FaceEntry& entry : group.faces) {
                if (fn(entry)) return true;
            }
            return false;
        };
        if (visitGroup(primary)) return true;
        for (FontGroup& group : primaryStyleGroups) {
            if (visitGroup(group)) return true;
        }
        for (FontGroup& group : nerdGroups) {
            if (visitGroup(group)) return true;
        }
        for (FontGroup& group : fallbackGroups) {
            if (visitGroup(group)) return true;
        }
        return false;
    }

    bool rasterizeIndex(FT_Face face, FT_UInt index, int maxWidthPx,
                        int maxHeightPx, bool synthesizeBold,
                        GlyphBitmap* out) const {
        if (index == 0) return false;

        if (FT_Load_Glyph(face, index,
                          FT_LOAD_RENDER | FT_LOAD_COLOR) != 0) {
            return false;
        }

        FT_GlyphSlot slot = face->glyph;
        const FT_Bitmap& bitmap = slot->bitmap;
        if (bitmap.width == 0 || bitmap.rows == 0 || !bitmap.buffer) {
            return false;
        }

        const int srcW = static_cast<int>(bitmap.width);
        const int srcH = static_cast<int>(bitmap.rows);
        const int pitch = static_cast<int>(bitmap.pitch);

        // Limits arrive in logical pixels; the bitmap is in device pixels.
        const int limitW = maxWidthPx > 0 ? scaleRound(maxWidthPx, scale) : 0;
        const int limitH =
            maxHeightPx > 0 ? scaleRound(maxHeightPx, scale) : 0;

        double fit = 1.0;
        // Grid-designed glyphs (Powerline separators, box drawing)
        // deliberately overshoot their advance and line box by a pixel or two
        // so adjacent cells tile seamlessly. Only shrink genuinely oversized
        // glyphs (a full-width fallback in a narrow cell, a fixed-size emoji
        // strike).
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
            out->rgba =
                resampleBGRA(bitmap.buffer, srcW, srcH, pitch, dstW, dstH);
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
            out->pixels =
                resampleGray(mono.data(), srcW, srcH, srcW, dstW, dstH);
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

    bool rasterizeFace(FT_Face face, uint32_t cp, int maxWidthPx,
                       int maxHeightPx, bool synthesizeBold,
                       GlyphBitmap* out) const {
        return rasterizeIndex(
            face, FT_Get_Char_Index(face, static_cast<FT_ULong>(cp)),
            maxWidthPx, maxHeightPx, synthesizeBold, out);
    }

    bool applySize(int sizePx, std::string* err) {
        if (primary.faces.empty() || !primary.faces[0].face) {
            if (err) *err = "font face is not loaded";
            return false;
        }
        if (sizePx < 1) sizePx = 1;
        FT_Face face = primary.faces[0].face;

        // Rasterise at the device resolution; every metric below is converted
        // back to logical pixels so the grid and all draw coordinates stay in
        // one space.
        const int newDevicePx = std::max(1, scaleRound(sizePx, scale));
        if (!configureSize(face, newDevicePx)) {
            if (err) *err = "cannot set font pixel size";
            return false;
        }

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
        devicePx = newDevicePx;

        // Faces loaded lazily are sized when they join; size every open face
        // now so a resize updates them too. Best effort as before.
        forEachFace([&](const FaceEntry& entry) {
            if (entry.face) configureSize(entry.face, newDevicePx);
            return false;
        });
        // The hb fonts cache advances derived from the old pixel size.
        dropShapingFonts();
        return true;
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
    impl_->language = spec.language.empty()
                          ? systemUiLanguage()
                          : resolveUiLanguage(spec.language);

    FT_Error e = FT_Init_FreeType(&impl_->library);
    if (e) {
        std::string error;
        setFtError(&error, "FT_Init_FreeType", e);
        return fail(std::move(error));
    }

    bool opened = false;
    if (!spec.path.empty()) {
        opened = impl_->openPrimaryPath(spec.path);
        if (!opened) {
            logWarn("font: cannot open configured font {}; trying system "
                    "monospace",
                    spec.path.c_str());
        }
    }
    if (!opened) {
        for (const char* path : kDefaultFontPaths) {
            if (impl_->openPrimaryPath(path)) {
                opened = true;
                break;
            }
        }
    }

    if (!opened) {
        impl_->release();
        if (!spec.path.empty()) {
            return fail("cannot open font: " + spec.path +
                        " and no usable system monospace font found");
        }
        return fail("no usable system monospace font found");
    }

    // Fallback chain: explicit paths win; otherwise platform defaults plus
    // Nerd Fonts discovered on the first missing glyph. Only one language-
    // selected CJK face opens now, everything else waits for a codepoint it
    // supplies.
    impl_->configureFallbackSources(spec.fallbackPaths);
    impl_->preloadCjkFace();

    std::string error;
    if (!impl_->applySize(impl_->spec.px, &error)) {
        impl_->release();
        return fail(std::move(error));
    }

    size_t loadedFaces = 0;
    size_t boldFaces = 0;
    size_t italicFaces = 0;
    impl_->forEachFace([&](const Impl::FaceEntry& entry) {
        ++loadedFaces;
        if (entry.style & 1u) ++boldFaces;
        if (entry.style & 2u) ++italicFaces;
        return false;
    });
    const std::string primaryName = faceName(impl_->primary.faces[0].face);
    logInfo("font: {} at {}px -> cell {}x{}, ascent {:.1f} "
            "(raster {:.2f}x, {} loaded faces, {} bold, {} italic, CJK {})",
            primaryName.c_str(), impl_->px, impl_->cw, impl_->ch,
            static_cast<double>(impl_->asc), impl_->scale, loadedFaces,
            boldFaces, italicFaces,
            impl_->cjkFaceName.empty() ? "none" : impl_->cjkFaceName.c_str());
    return {};
}

void FontProvider::shutdown() {
    if (impl_) impl_->release();
}

Result<void> FontProvider::setSize(int px) {
    if (!impl_ || impl_->primary.faces.empty()) {
        return fail("font provider is not initialised");
    }
    std::string error;
    if (!impl_->applySize(px, &error)) return fail(std::move(error));
    return {};
}

int FontProvider::cellWidth() const {
    return impl_ ? impl_->cw : 0;
}

int FontProvider::cellHeight() const {
    return impl_ ? impl_->ch : 0;
}

float FontProvider::ascent() const {
    return impl_ ? impl_->asc : 0.0f;
}

int FontProvider::pxSize() const {
    return impl_ ? impl_->px : 0;
}

bool FontProvider::hasGlyph(uint32_t cp) const {
    return impl_ && !impl_->primary.faces.empty() &&
           impl_->faceFor(cp) != nullptr;
}

uint32_t FontProvider::glyphIndex(uint32_t cp) const {
    if (!impl_ || impl_->primary.faces.empty()) return 0;
    return static_cast<uint32_t>(FT_Get_Char_Index(
        impl_->primary.faces[0].face, static_cast<FT_ULong>(cp)));
}

bool FontProvider::rasterize(uint32_t cp, uint32_t style, int maxWidthPx,
                             int maxHeightPx, GlyphBitmap* out) const {
    if (!out) return false;
    *out = GlyphBitmap{};
    if (!impl_ || impl_->primary.faces.empty()) return false;
    Impl& d = *impl_;
    d.ensurePrimaryStyle(style);
    d.ensureGlyphCandidate(cp);

    // Colour emoji first for emoji codepoints: DejaVu Sans has monochrome
    // outlines for some pictographs and would otherwise shadow the colour
    // glyph when it comes earlier in the fallback chain.
    if (prefersColorGlyph(cp)) {
        const bool done = d.forEachFace(
            [&](const Impl::FaceEntry& entry) -> bool {
                if (!entry.face || !entry.color) return false;
                const bool synthesizeBold =
                    (style & 1u) && !(entry.style & 1u);
                if (!d.rasterizeFace(entry.face, cp, maxWidthPx, maxHeightPx,
                                     synthesizeBold, out)) {
                    return false;
                }
                return true;
            });
        if (done) return true;
    }

    // Two passes: an exact style match first (the bold face of a .ttc renders
    // bold properly), then any face that has the glyph, emboldened by hand.
    for (int pass = 0; pass < 2; ++pass) {
        const bool done =
            d.forEachFace([&](const Impl::FaceEntry& entry) -> bool {
                if (!entry.face) return false;
                const uint32_t entryStyle = entry.style & 3u;
                if (pass == 0 && entryStyle != (style & 3u)) return false;
                if (pass == 1 && entryStyle == (style & 3u)) return false;

                const bool synthesizeBold =
                    (style & 1u) && !(entryStyle & 1u);
                if (!d.rasterizeFace(entry.face, cp, maxWidthPx, maxHeightPx,
                                     synthesizeBold, out)) {
                    return false;
                }
                return true;
            });
        if (done) return true;
    }
    *out = GlyphBitmap{};
    return false;
}

bool FontProvider::rasterizeGlyphIndex(uint32_t baseCp, uint32_t glyph,
                                       uint32_t style, int maxWidthPx,
                                       int maxHeightPx,
                                       GlyphBitmap* out) const {
    if (!out) return false;
    *out = GlyphBitmap{};
    if (!impl_ || impl_->primary.faces.empty() || glyph == 0) return false;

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
    if (!impl_ || impl_->primary.faces.empty() || cps.empty()) return false;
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
