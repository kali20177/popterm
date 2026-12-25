// Static update manifest published with each stable GitHub Release.
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "core/Result.h"

namespace pt {

struct UpdateAsset {
    std::string platform;
    std::string arch;
    std::string distro;
    std::string release;
    std::string name;
    std::string url;
    std::string sha256;
    long long size = 0;
};

struct UpdateManifest {
    int schema = 0;
    std::string version;
    std::string tag;
    std::string page;
    std::string publishedAt;
    std::string notes;
    std::vector<UpdateAsset> assets;
};

// Parses and validates update.json. Unknown schema versions, missing or
// mistyped fields, non-https URLs and malformed asset metadata are errors; an
// empty or absent `notes` is allowed.
Result<UpdateManifest> parseUpdateManifest(std::string_view json);

// Shared validation for manifest/state asset metadata.
bool isValidSha256Hex(std::string_view text);
bool isValidAssetName(std::string_view name);

// Finds the asset with exact platform/arch/distro/release metadata, or
// nullptr when the manifest does not list one.
const UpdateAsset* findUpdateAsset(const UpdateManifest& manifest,
                                   std::string_view platform,
                                   std::string_view arch,
                                   std::string_view distro = {},
                                   std::string_view release = {});

}  // namespace pt
