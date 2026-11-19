#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include <Archive.h>
#include <AssetTypes.h>
#include <Utils/File.h>

namespace AssetCompiler
{
    struct Links
    {
        std::span<const AssetId> dependencies;
        std::span<const AssetId> streamed_dependencies;
    };

    template<typename T>
    SaveResult SaveAsset(const std::filesystem::path& path, T& asset, const Links& links, std::span<const u8> bulk = {})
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

    // Indexes the cooked files under the directory in Assets.manifest. Refuses two paths
    // with one ID, a dependency that was not cooked and a dependency cycle, which the
    // runtime would meet as the wrong asset or a load that never finishes.
    SaveResult SaveRegistry(const std::filesystem::path& directory, std::span<const std::string> paths, std::string& error);

    // Packs Assets.manifest and the cooked files it lists into one file, compressed in
    // blocks as AssetPackageIndex lays them out, which PackageAssetSource reads.
    SaveResult SavePackage(const std::filesystem::path& directory, const std::filesystem::path& package, std::string& error);
}
