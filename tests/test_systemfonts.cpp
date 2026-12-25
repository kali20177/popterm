// Platform font lookup: the returned faces must exist and be de-duplicated,
// and every face index must fit a signed collection selector.
#include <cstdio>
#include <filesystem>
#include <string>
#include <unordered_set>

#include "app/SystemFonts.h"

using namespace pt;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, \
                         __LINE__, #cond);                              \
            ++gFailures;                                                \
        }                                                               \
    } while (0)

void checkFaces(const char* role, const std::vector<SystemFontFace>& faces,
                bool allowEmpty) {
    if (faces.empty()) {
        if (!allowEmpty) {
            std::fprintf(stderr, "%s: no font resolved\n", role);
            ++gFailures;
        }
        return;
    }
    std::unordered_set<std::string> seen;
    for (const SystemFontFace& face : faces) {
        const std::filesystem::path path(face.path);
        if (!path.is_absolute() || !std::filesystem::is_regular_file(path)) {
            std::fprintf(stderr, "%s: bad font path %s\n", role,
                         face.path.c_str());
            ++gFailures;
        }
        if (face.face < 0) {
            std::fprintf(stderr, "%s: negative face index for %s\n", role,
                         face.path.c_str());
            ++gFailures;
        }
        const std::string key = face.path + "#" + std::to_string(face.face);
        if (!seen.insert(key).second) {
            std::fprintf(stderr, "%s: duplicate face %s\n", role,
                         key.c_str());
            ++gFailures;
        }
    }
}

}  // namespace

int main() {
    checkFaces("sans", resolveSystemSansFonts(), false);
    checkFaces("mono", resolveSystemMonoFonts(), false);
    checkFaces("cjk", resolveSystemCjkFonts(), true);
    if (gFailures == 0) std::printf("system font checks passed\n");
    return gFailures == 0 ? 0 : 1;
}
