// Owns the read-only font file mappings backing an ImGui font atlas.
//
// Dear ImGui 1.93 keeps pointers to the font bytes for the whole lifetime of
// the context, including across ClearFonts() only if AddFontFromMemoryTTF()
// was called with FontDataOwnedByAtlas = false. This owner therefore outlives
// the context, maps each path once while that context lives, and must be
// cleared only after the context has been destroyed (or its fonts cleared).
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "core/MappedFile.h"
#include "core/Result.h"

namespace pt {

class FontMappings {
public:
    FontMappings() = default;
    FontMappings(const FontMappings&) = delete;
    FontMappings& operator=(const FontMappings&) = delete;

    // Returns the mapping for `path`, opening it on first use. Repeated
    // requests for the same path share one mapping. Failed opens are not
    // cached.
    Result<const MappedFile*> map(const std::string& path);

    // Releases every mapping. Callers must first destroy the ImGui context
    // (or call ClearFonts()) so nothing can still read through the pointers.
    void clear();

    std::size_t size() const { return entries_.size(); }
    bool empty() const { return entries_.empty(); }

private:
    struct Entry {
        std::string path;
        MappedFile file;
    };

    std::vector<Entry> entries_;
};

}  // namespace pt
