#include "app/FontCatalog.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace pt {
namespace {

constexpr std::size_t kMaxFontFiles = 1000;

std::string lowerAscii(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

bool hasFontExtension(const std::filesystem::path& path) {
    const std::string ext = lowerAscii(path.extension().string());
    return ext == ".ttf" || ext == ".otf" || ext == ".ttc" || ext == ".otc";
}

struct FontName {
    std::string family;
    int styleRank = 0;  // 0 = regular/book, 1 = light/medium, 2 = the rest
};

// Rank of one style word; -1 when the word belongs to the family name.
// Concatenations such as "BoldItalic" or "SemiBold" count as one word.
// "Roman" is deliberately absent: "Times New Roman" is a family name.
int styleTokenRank(std::string token) {
    token = lowerAscii(std::move(token));
    if (token.empty()) return -1;
    const bool numeric =
        std::all_of(token.begin(), token.end(), [](unsigned char c) {
            return std::isdigit(c) != 0;
        });
    if (numeric) return 2;

    struct Part {
        std::string_view text;
        int rank;
    };
    // Longer words first so "SemiBold"/"ExtraLight" win over their tails.
    static constexpr Part kParts[] = {
        {"semibold", 2},   {"demibold", 2},   {"extrabold", 2},
        {"extralight", 1}, {"ultralight", 1}, {"semilight", 1},
        {"bolditalic", 2}, {"boldoblique", 2},
        {"regular", 0},    {"normal", 0},     {"book", 0},
        {"light", 1},      {"medium", 1},
        {"black", 2},      {"heavy", 2},      {"thin", 2},
        {"bold", 2},       {"italic", 2},     {"oblique", 2},
        {"condensed", 2},  {"expanded", 2},   {"narrow", 2},
        {"wide", 2},
    };

    int rank = -1;
    while (!token.empty()) {
        bool matched = false;
        for (const Part& part : kParts) {
            if (token.size() >= part.text.size() &&
                token.compare(0, part.text.size(), part.text) == 0) {
                token.erase(0, part.text.size());
                rank = rank < 0 ? part.rank : std::min(rank, part.rank);
                matched = true;
                break;
            }
        }
        if (!matched) return -1;
    }
    return rank;
}

// "DejaVuSansMono-BoldOblique.otf" -> {"DejaVuSansMono", rank 2}.
// "Menlo.ttc" -> {"Menlo", rank 0}. The extension is never part of the name.
FontName parseFontName(const std::filesystem::path& path) {
    const std::string stem = path.stem().string();
    std::vector<std::string> words;
    std::string current;
    for (const char c : stem) {
        if (c == '-' || c == '_' || c == ' ') {
            if (!current.empty()) {
                words.push_back(std::move(current));
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) words.push_back(std::move(current));

    FontName name;
    while (!words.empty()) {
        const int rank = styleTokenRank(words.back());
        if (rank < 0) break;
        name.styleRank = std::max(name.styleRank, rank);
        words.pop_back();
    }
    for (const std::string& word : words) {
        if (!name.family.empty()) name.family.push_back(' ');
        name.family += word;
    }
    if (name.family.empty()) name.family = stem;
    return name;
}

std::vector<std::string> fontDirectories() {
    std::vector<std::string> dirs;
#if defined(__APPLE__)
    dirs.push_back("/System/Library/Fonts");
    dirs.push_back("/System/Library/Fonts/Supplemental");
    dirs.push_back("/Library/Fonts");
    if (const char* home = std::getenv("HOME")) {
        dirs.push_back(std::string(home) + "/Library/Fonts");
    }
#else
    dirs.push_back("/usr/share/fonts");
    dirs.push_back("/usr/local/share/fonts");
    if (const char* home = std::getenv("HOME")) {
        dirs.push_back(std::string(home) + "/.fonts");
        dirs.push_back(std::string(home) + "/.local/share/fonts");
    }
#endif
    return dirs;
}

std::vector<std::string> discoverFontFiles(
    const std::vector<std::string>& directories) {
    std::vector<std::string> files;
    for (const std::string& dir : directories) {
        std::error_code ec;
        std::filesystem::recursive_directory_iterator it(
            dir, std::filesystem::directory_options::skip_permission_denied,
            ec);
        const std::filesystem::recursive_directory_iterator end;
        while (!ec && it != end) {
            std::error_code entryEc;
            if (it->is_regular_file(entryEc) && !entryEc &&
                hasFontExtension(it->path())) {
                files.push_back(it->path().string());
                if (files.size() >= kMaxFontFiles) break;
            }
            it.increment(ec);
        }
        if (files.size() >= kMaxFontFiles) break;
    }
    return files;
}

}  // namespace

std::string fontFamilyName(const std::string& path) {
    return parseFontName(std::filesystem::path(path)).family;
}

std::vector<FontFamily> groupFontFamilies(
    const std::vector<std::string>& files) {
    struct Candidate {
        FontFamily family;
        std::string lowerFamily;
        int styleRank = 0;
    };

    std::vector<Candidate> candidates;
    candidates.reserve(files.size());
    for (const std::string& path : files) {
        const FontName name = parseFontName(std::filesystem::path(path));
        candidates.push_back(Candidate{FontFamily{path, name.family},
                                       lowerAscii(name.family),
                                       name.styleRank});
    }

    // One representative per family. Keep the most regular face; ties break
    // on the path so the choice is stable across scans.
    std::vector<Candidate> families;
    std::unordered_map<std::string, std::size_t> index;
    for (Candidate& candidate : candidates) {
        const auto found = index.find(candidate.lowerFamily);
        if (found == index.end()) {
            index.emplace(candidate.lowerFamily, families.size());
            families.push_back(std::move(candidate));
            continue;
        }
        Candidate& best = families[found->second];
        if (candidate.styleRank < best.styleRank ||
            (candidate.styleRank == best.styleRank &&
             candidate.family.path < best.family.path)) {
            best = std::move(candidate);
        }
    }
    std::sort(families.begin(), families.end(),
              [](const Candidate& a, const Candidate& b) {
                  if (a.lowerFamily != b.lowerFamily) {
                      return a.lowerFamily < b.lowerFamily;
                  }
                  return a.family.path < b.family.path;
              });

    std::vector<FontFamily> out;
    out.reserve(families.size());
    for (Candidate& family : families) {
        out.push_back(std::move(family.family));
    }
    return out;
}

FontCatalog::FontCatalog() : directories_(fontDirectories()) {}

FontCatalog::FontCatalog(std::vector<std::string> directories)
    : directories_(std::move(directories)) {}

const std::vector<FontFamily>& FontCatalog::families() {
    if (!scanned_) {
        families_ = groupFontFamilies(discoverFontFiles(directories_));
        scanned_ = true;
    }
    return families_;
}

std::vector<FontFamily> discoverFontFamilies() {
    FontCatalog catalog;
    return catalog.families();
}

}  // namespace pt
