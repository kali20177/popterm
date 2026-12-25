#include "app/SystemFonts.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreText/CoreText.h>
#elif defined(__linux__)
#include <fontconfig/fontconfig.h>
#endif

namespace pt {
namespace {

#if defined(__APPLE__)
std::string fileUrlPath(CFURLRef url) {
    if (!url) return {};
    CFStringRef path = CFURLCopyFileSystemPath(url, kCFURLPOSIXPathStyle);
    if (!path) return {};
    std::string out;
    const CFIndex maxBytes =
        CFStringGetMaximumSizeOfFileSystemRepresentation(path);
    if (maxBytes > 0) {
        out.resize(static_cast<std::size_t>(maxBytes) + 1);
        if (CFStringGetFileSystemRepresentation(
                path, out.data(), static_cast<CFIndex>(out.size()))) {
            out.resize(std::strlen(out.c_str()));
        } else {
            out.clear();
        }
    }
    CFRelease(path);
    return out;
}

std::vector<SystemFontFace> facesFromCtFont(CTFontRef font) {
    if (!font) return {};
    std::vector<SystemFontFace> out;
    CTFontDescriptorRef descriptor = CTFontCopyFontDescriptor(font);
    if (!descriptor) return out;
    CFTypeRef url =
        CTFontDescriptorCopyAttribute(descriptor, kCTFontURLAttribute);
    CFRelease(descriptor);
    if (url) {
        if (CFGetTypeID(url) == CFURLGetTypeID()) {
            std::string path = fileUrlPath(static_cast<CFURLRef>(url));
            if (!path.empty()) {
                out.push_back(SystemFontFace{std::move(path), 0});
            }
        }
        CFRelease(url);
    }
    return out;
}

std::vector<SystemFontFace> namedCtFontFaces(CFStringRef name) {
    CTFontRef font = CTFontCreateWithName(name, 13.0, nullptr);
    std::vector<SystemFontFace> out = facesFromCtFont(font);
    if (font) CFRelease(font);
    return out;
}

std::vector<SystemFontFace> systemUiCtFontFaces(CTFontUIFontType type) {
    CTFontRef font = CTFontCreateUIFontForLanguage(type, 13.0, nullptr);
    std::vector<SystemFontFace> out = facesFromCtFont(font);
    if (font) CFRelease(font);
    return out;
}
#elif defined(__linux__)
constexpr std::size_t kMaxFontCandidates = 4;

std::string lowerAscii(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

bool isSfntPath(const std::string& path) {
    const std::string ext =
        lowerAscii(std::filesystem::path(path).extension().string());
    return ext == ".ttf" || ext == ".otf" || ext == ".ttc" || ext == ".otc";
}

struct PatternDeleter {
    void operator()(FcPattern* pattern) const noexcept {
        FcPatternDestroy(pattern);
    }
};

struct FontSetDeleter {
    void operator()(FcFontSet* fonts) const noexcept {
        FcFontSetDestroy(fonts);
    }
};

struct CharSetDeleter {
    void operator()(FcCharSet* charset) const noexcept {
        FcCharSetDestroy(charset);
    }
};

// FcInit loads the font configuration and caches for the whole process; keep
// them alive across settings reloads and release them only when the process
// exits (also keeps LeakSanitizer clean for short-lived test binaries).
class FontconfigLifecycle {
public:
    FontconfigLifecycle() : ready_(FcInit() != 0) {}
    ~FontconfigLifecycle() {
        if (ready_) FcFini();
    }
    FontconfigLifecycle(const FontconfigLifecycle&) = delete;
    FontconfigLifecycle& operator=(const FontconfigLifecycle&) = delete;
    bool ready() const { return ready_; }

private:
    bool ready_ = false;
};

bool fontconfigReady() {
    static const FontconfigLifecycle lifecycle;
    return lifecycle.ready();
}

std::vector<SystemFontFace> fontconfigFaces(const char* family,
                                            const char* language,
                                            FcChar32 requiredCodepoint) {
    if (!fontconfigReady()) return {};
    FcPattern* rawPattern = FcPatternCreate();
    if (!rawPattern) return {};
    std::unique_ptr<FcPattern, PatternDeleter> pattern(rawPattern);

    const auto addString = [&](const char* object, const char* value) {
        FcPatternAddString(pattern.get(), object,
                           reinterpret_cast<const FcChar8*>(value));
    };
    addString(FC_FAMILY, family);
    FcPatternAddInteger(pattern.get(), FC_WEIGHT, FC_WEIGHT_REGULAR);
    FcPatternAddInteger(pattern.get(), FC_SLANT, FC_SLANT_ROMAN);
    FcPatternAddInteger(pattern.get(), FC_WIDTH, FC_WIDTH_NORMAL);
    FcPatternAddBool(pattern.get(), FC_SCALABLE, FcTrue);
    if (language) addString(FC_LANG, language);

    std::unique_ptr<FcCharSet, CharSetDeleter> required;
    if (requiredCodepoint != 0) {
        required.reset(FcCharSetCreate());
        if (!required) return {};
        FcCharSetAddChar(required.get(), requiredCodepoint);
        FcPatternAddCharSet(pattern.get(), FC_CHARSET, required.get());
    }

    FcConfigSubstitute(nullptr, pattern.get(), FcMatchPattern);
    FcDefaultSubstitute(pattern.get());
    FcResult result = FcResultNoMatch;
    FcCharSet* rawResultCharset = nullptr;
    FcFontSet* rawFonts = FcFontSort(nullptr, pattern.get(), FcTrue,
                                     &rawResultCharset, &result);
    std::unique_ptr<FcFontSet, FontSetDeleter> fonts(rawFonts);
    std::unique_ptr<FcCharSet, CharSetDeleter> resultCharset(
        rawResultCharset);
    if (!fonts || fonts->nfont <= 0) return {};

    std::vector<SystemFontFace> out;
    std::unordered_set<std::string> seen;
    for (int i = 0; i < fonts->nfont &&
                    out.size() < kMaxFontCandidates;
         ++i) {
        FcPattern* font = fonts->fonts[i];
        FcChar8* file = nullptr;
        if (FcPatternGetString(font, FC_FILE, 0, &file) != FcResultMatch ||
            !file) {
            continue;
        }
        FcBool scalable = FcTrue;
        if (FcPatternGetBool(font, FC_SCALABLE, 0, &scalable) ==
                FcResultMatch &&
            !scalable) {
            continue;
        }
        if (requiredCodepoint != 0) {
            FcCharSet* covered = nullptr;
            if (FcPatternGetCharSet(font, FC_CHARSET, 0, &covered) !=
                    FcResultMatch ||
                !covered ||
                !FcCharSetHasChar(covered, requiredCodepoint)) {
                continue;
            }
        }
        int faceIndex = 0;
        if (FcPatternGetInteger(font, FC_INDEX, 0, &faceIndex) ==
                FcResultMatch &&
            faceIndex < 0) {
            faceIndex = 0;
        }
        std::string path(reinterpret_cast<const char*>(file));
        if (!isSfntPath(path)) continue;
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec) || ec) continue;
        if (!seen.insert(path + "#" + std::to_string(faceIndex)).second) {
            continue;
        }
        out.push_back(SystemFontFace{std::move(path), faceIndex});
    }
    return out;
}
#endif

}  // namespace

std::vector<SystemFontFace> resolveSystemSansFonts() {
#if defined(__APPLE__)
    std::vector<SystemFontFace> faces =
        systemUiCtFontFaces(kCTFontUIFontSystem);
    if (faces.empty()) faces = namedCtFontFaces(CFSTR("Helvetica"));
    return faces;
#elif defined(__linux__)
    return fontconfigFaces("sans-serif", nullptr, 0);
#else
    return {};
#endif
}

std::vector<SystemFontFace> resolveSystemMonoFonts() {
#if defined(__APPLE__)
    std::vector<SystemFontFace> faces =
        systemUiCtFontFaces(kCTFontUIFontUserFixedPitch);
    if (faces.empty()) faces = namedCtFontFaces(CFSTR("Menlo"));
    return faces;
#elif defined(__linux__)
    return fontconfigFaces("monospace", nullptr, 0);
#else
    return {};
#endif
}

std::vector<SystemFontFace> resolveSystemCjkFonts() {
#if defined(__APPLE__)
    CTFontRef base =
        CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, 13.0,
                                      CFSTR("zh-Hans"));
    if (!base) base = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem,
                                                   13.0, nullptr);
    if (!base) return {};
    CTFontRef fallback =
        CTFontCreateForString(base, CFSTR("中"), CFRangeMake(0, 1));
    CFRelease(base);
    std::vector<SystemFontFace> faces = facesFromCtFont(fallback);
    if (fallback) CFRelease(fallback);
    if (faces.empty()) faces = namedCtFontFaces(CFSTR("PingFang SC"));
    if (faces.empty()) {
        faces = namedCtFontFaces(CFSTR("Hiragino Sans GB"));
    }
    return faces;
#elif defined(__linux__)
    return fontconfigFaces("sans-serif", "zh-cn", 0x4E2DU);
#else
    return {};
#endif
}

}  // namespace pt
