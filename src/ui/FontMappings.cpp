#include "ui/FontMappings.h"

#include <utility>

namespace pt {

Result<const MappedFile*> FontMappings::map(const std::string& path) {
    for (const Entry& entry : entries_) {
        if (entry.path == path) return &entry.file;
    }
    auto opened = MappedFile::open(path);
    if (!opened) return std::unexpected(std::move(opened.error()));
    entries_.push_back(Entry{path, std::move(*opened)});
    return &entries_.back().file;
}

void FontMappings::clear() { entries_.clear(); }

}  // namespace pt
