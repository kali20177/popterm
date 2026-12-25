// Platform font-service lookup for the settings panel's built-in faces.
//
// Linux resolves the desktop's generic sans-serif and monospace families
// through fontconfig; macOS asks CoreText for the system UI and fixed-pitch
// fonts. Results are ordered best-first with the collection face index
// attached, so callers never probe distro-specific file paths.
#pragma once

#include <string>
#include <vector>

namespace pt {

struct SystemFontFace {
    std::string path;
    int face = 0;
};

// Empty when the platform font service finds no usable face.
std::vector<SystemFontFace> resolveSystemSansFonts();
std::vector<SystemFontFace> resolveSystemMonoFonts();
std::vector<SystemFontFace> resolveSystemCjkFonts();

}  // namespace pt
