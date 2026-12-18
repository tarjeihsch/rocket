#include "AssetTypes.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include <Archive.h>
#include <Log.h>
#include <zstd.h>

static constexpr const char* RegistryFile = "Assets.manifest";

static int Seek(std::FILE* file, u64 offset)
{
#if RK_PLATFORM_WINDOWS
    return _fseeki64(file, static_cast<i64>(offset), SEEK_SET);
#elif RK_PLATFORM_LINUX
    return fseeko(file, static_cast<off_t>(offset), SEEK_SET);
#endif
}

static bool ReadFile(const std::filesystem::path& path, u64 offset, void* destination, u64 size)
{
    std::FILE* file = std::fopen(path.string().c_str(), "rb");

    if (file == nullptr)
    {
        return false;
    }

    // One fread of the whole range reads it from the file straight into the
    // destination. A stream would copy it through a small buffer of its own.
    const bool read = Seek(file, offset) == 0 && std::fread(destination, 1, size, file) == size;
    std::fclose(file);

    return read;
}

// Reads what an ArchiveWriter wrote into the size bytes of the file from the offset, such as
// the manifest.
template<typename T>
static bool ReadArchiveFile(const std::filesystem::path& path, u64 offset, u64 size, T& value)
{
    std::vector<u8> data(size);

    if (!ReadFile(path, offset, data.data(), data.size()))
    {
        Log::Error("[Asset] %s cannot be read\n", path.string().c_str());
        return false;
    }

    ArchiveReader reader(data);
    reader >> value;

    if (reader.IsError())
    {
        Log::Error("[Asset] %s was not cooked for this build\n", path.string().c_str());
        return false;
    }

    return true;
}

LooseAssetSource::LooseAssetSource(std::filesystem::path root)
    : root(std::move(root))
{
}

bool LooseAssetSource::ReadRegistry(AssetRegistry& registry)
{
    const std::filesystem::path path = root / RegistryFile;

    // A file that is missing has no size, and then fails to open.
    std::error_code error;
    const u64 size = std::filesystem::file_size(path, error);

    return ReadArchiveFile(path, 0, error ? 0 : size, registry);
}

u64 LooseAssetSource::GetSize(const AssetRecord& record)
{
    std::error_code error;
    const u64 size = std::filesystem::file_size(root / record.path, error);

    return error ? 0 : size;
}

bool LooseAssetSource::Read(const AssetRecord& record, u64 offset, void* destination, u64 size)
{
    return ReadFile(root / record.path, offset, destination, size);
}

std::filesystem::path LooseAssetSource::GetWatchDirectory() const
{
    return root;
}

PackageAssetSource::PackageAssetSource(std::filesystem::path path)
    : path(std::move(path))
{
}

bool PackageAssetSource::ReadRegistry(AssetRegistry& registry)
{
    std::error_code error;
    const u64 file_size = std::filesystem::file_size(path, error);
    u64 index_size = 0;

    // A size past the end of the file was not written by the cooker, so it is not allocated.
    if (error || !ReadFile(path, 0, &index_size, sizeof(index_size)) || index_size > file_size - sizeof(index_size))
    {
        Log::Error("[Asset] %s cannot be read\n", path.string().c_str());
        return false;
    }

    AssetPackageIndex index;

    if (!ReadArchiveFile(path, sizeof(index_size), index_size, index))
    {
        return false;
    }

    // The blocks follow the index, those of each file in the order of the registry.
    block_offsets.assign(1, sizeof(index_size) + index_size);

    for (const u32 block_size : index.block_sizes)
    {
        block_offsets.push_back(block_offsets.back() + block_size);
    }

    u64 block_count = 0;

    for (const AssetRecord& record : index.registry.records)
    {
        first_blocks[record.id] = block_count;
        block_count += (record.size + AssetPackageIndex::BlockSize - 1) / AssetPackageIndex::BlockSize;
    }

    if (block_count != index.block_sizes.size() || block_offsets.back() > file_size)
    {
        Log::Error("[Asset] %s does not hold the blocks its index lists\n", path.string().c_str());
        return false;
    }

    registry = std::move(index.registry);

    return true;
}

u64 PackageAssetSource::GetSize(const AssetRecord& record)
{
    return record.size;
}

bool PackageAssetSource::Read(const AssetRecord& record, u64 offset, void* destination, u64 size)
{
    if (offset + size > record.size)
    {
        return false;
    }

    if (size == 0)
    {
        return true;
    }

    constexpr u64 BlockSize = AssetPackageIndex::BlockSize;
    const u64 base = first_blocks.at(record.id);
    const u64 first = offset / BlockSize;
    const u64 last = (offset + size - 1) / BlockSize;

    // The blocks of the range lie one after another, so one read takes them all.
    const u64 start = block_offsets[base + first];
    std::vector<u8> stored(block_offsets[base + last + 1] - start);

    if (!ReadFile(path, start, stored.data(), stored.size()))
    {
        return false;
    }

    std::vector<u8> scratch;

    for (u64 index = first; index <= last; ++index)
    {
        const u64 block_start = index * BlockSize;
        const u64 block_size = Math::Min(BlockSize, record.size - block_start);
        const std::span<const u8> block(stored.data() + (block_offsets[base + index] - start), block_offsets[base + index + 1] - block_offsets[base + index]);

        // The part of the block the range takes, and where it goes.
        const u64 from = Math::Max(offset, block_start) - block_start;
        const u64 to = Math::Min(offset + size, block_start + block_size) - block_start;
        u8* target = static_cast<u8*>(destination) + (block_start + from - offset);

        if (block.size() == block_size)
        {
            std::memcpy(target, block.data() + from, to - from);
            continue;
        }

        // A block the range takes whole decompresses straight into the destination.
        const bool whole = from == 0 && to == block_size;
        scratch.resize(whole ? 0 : block_size);
        u8* output = whole ? target : scratch.data();

        if (ZSTD_decompress(output, block_size, block.data(), block.size()) != block_size)
        {
            return false;
        }

        if (!whole)
        {
            std::memcpy(target, scratch.data() + from, to - from);
        }
    }

    return true;
}

std::filesystem::path PackageAssetSource::GetWatchDirectory() const
{
    return {};
}
