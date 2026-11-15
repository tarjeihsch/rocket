#pragma once

#include <string>
#include <type_traits>
#include <vector>

#include <Archive.h>
#include <CoreTypes.h>

// An asset is named by HashName of its cooked path under Assets/, such as
// "Models/Cube.model". The cooking tools hash the same path, so a cooked
// level refers to an asset by the ID the runtime loads it under, and Graphics
// keeps the GPU half of an asset under that same ID.
using AssetId = u64;

inline constexpr AssetId InvalidAssetId = 0;

struct AssetHeader
{
    u32 magic = 0;
    u32 version = 0;
    u64 bulk_size = 0;
    std::vector<AssetId> dependencies;
    std::vector<AssetId> streamed_dependencies;

    friend Archive& operator<<(Archive& archive, AssetHeader& header)
    {
        archive << header.magic << header.version << header.bulk_size << header.dependencies << header.streamed_dependencies;
        return archive;
    }
};

struct AssetRecord
{
    AssetId id = InvalidAssetId;
    u32 type = 0;
    u64 size = 0;
    u64 content_hash = 0;
    std::string path;
    std::vector<AssetId> dependencies;
    std::vector<AssetId> streamed_dependencies;

    friend Archive& operator<<(Archive& archive, AssetRecord& record)
    {
        archive << record.id << record.type << record.size << record.content_hash << record.path << record.dependencies << record.streamed_dependencies;
        return archive;
    }
};

struct AssetRegistry
{
    static constexpr u32 Magic = 0x54464E4Du;
    static constexpr u32 Version = 2;

    std::vector<AssetRecord> records;

    friend Archive& operator<<(Archive& archive, AssetRegistry& registry)
    {
        u32 magic = Magic;
        u32 version = Version;
        archive << magic << version;

        if (archive.IsLoading() && (magic != Magic || version != Version))
        {
            archive.SetError();
            return archive;
        }

        archive << registry.records;
        return archive;
    }
};

// The payload of a cooked asset, which follows its header. A trivially copyable type is
// the payload itself, after the size it is checked against. Its size comes first, the way
// a component set in a level image is guarded, so a payload cooked against another layout
// is refused instead of misread. Any other type declares an operator<< for Archive.
template<typename T>
void SerializeAssetPayload(Archive& archive, T& asset)
{
    if constexpr (std::is_trivially_copyable_v<T>)
    {
        u64 size = sizeof(T);
        archive << size;

        if (size != sizeof(T))
        {
            archive.SetError();
            return;
        }

        archive.Serialize(&asset, sizeof(T));
    }
    else
    {
        archive << asset;
    }
}
