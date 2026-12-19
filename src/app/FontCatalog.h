// Font-family catalog for the settings panel.
//
// Scans the standard system and user font folders for font files and
// collapses style variants (Regular/Bold/Italic/...) into one entry per
// family. The rasterizer loads the neighbouring style faces itself, so a
// family only needs its regular file as the representative. No SDL or ImGui
// dependencies: this is settings logic and is unit-tested with the rest of
// popterm_config.
#pragma once

#include <string>
#include <vector>

namespace pt {

struct FontFamily {
    std::string path;    // representative file (prefer a regular face)
    std::string family;  // display name, no extension or style suffix
};

// "DejaVuSansMono-BoldOblique.otf" -> "DejaVuSansMono".
std::string fontFamilyName(const std::string& path);

// Groups `files` into one entry per family. The representative is chosen
// regular/book first, then light/medium, then everything else; ties break on
// the path. Sorted by case-folded family name. Paths need not exist, which is
// what makes the grouping testable without a font installation.
std::vector<FontFamily> groupFontFamilies(const std::vector<std::string>& files);

// Scans the standard font folders and groups every .ttf/.otf/.ttc/.otc file
// found there.
std::vector<FontFamily> discoverFontFamilies();

// Caches one directory scan for callers that reopen the settings panel. The
// first families() call walks the directories; later calls return the same
// result without touching the filesystem. The directory list is supplied in
// the constructor so tests can scan a private tree.
class FontCatalog {
public:
    FontCatalog();
    explicit FontCatalog(std::vector<std::string> directories);

    const std::vector<FontFamily>& families();

private:
    std::vector<std::string> directories_;
    std::vector<FontFamily> families_;
    bool scanned_ = false;
};

}  // namespace pt
