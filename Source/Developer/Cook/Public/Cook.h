#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include <Archive.h>
#include <AssetFormat.h>
#include <CoreTypes.h>
#include <Utils/File.h>

namespace Cook
{
    struct AssetLinks
    {
        std::span<const AssetId> dependencies;
        std::span<const AssetId> streamed_dependencies;
    };

    template<typename T>
    SaveResult SaveAsset(const std::filesystem::path& path, T& asset, const AssetLinks& links, std::span<const u8> bulk = {})
    {
        AssetHeader header;
        header.magic = T::AssetMagic;
        header.version = T::AssetVersion;
        header.bulk_size = bulk.size();
        header.dependencies.assign(links.dependencies.begin(), links.dependencies.end());
        header.streamed_dependencies.assign(links.streamed_dependencies.begin(), links.streamed_dependencies.end());

        std::vector<u8> data;
        MemoryWriter writer(data);
        writer << header;
        SerializeAssetPayload(writer, asset);
        data.insert(data.end(), bulk.begin(), bulk.end());

        return SaveFileAtomic(path, data);
    }

    SaveResult SaveRegistry(const std::filesystem::path& directory, std::span<const std::string> paths, std::string& error);
}
