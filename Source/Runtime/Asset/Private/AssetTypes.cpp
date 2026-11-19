#include "AssetTypes.h"

#include <cstdio>
#include <utility>
#include <vector>

#include <Archive.h>
#include <Log.h>

static constexpr const char* RegistryFile = "Assets.manifest";

static int Seek(std::FILE* file, u64 offset)
{
#if defined(_WIN32)
    return _fseeki64(file, static_cast<i64>(offset), SEEK_SET);
#else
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

// Reads the manifest that is the size bytes of the file from the offset.
static bool ReadRegistryFile(const std::filesystem::path& path, u64 offset, u64 size, AssetRegistry& registry)
{
    std::vector<u8> data(size);

    if (!ReadFile(path, offset, data.data(), data.size()))
    {
        Log::Error("[Asset] %s cannot be read\n", path.string().c_str());
        return false;
    }

    MemoryReader reader(data);
    reader << registry;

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

    return ReadRegistryFile(path, 0, error ? 0 : size, registry);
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
    u64 manifest_size = 0;

    // A size past the end of the file was not written by the cooker, so it is not allocated.
    if (error || !ReadFile(path, 0, &manifest_size, sizeof(manifest_size)) || manifest_size > file_size - sizeof(manifest_size))
    {
        Log::Error("[Asset] %s cannot be read\n", path.string().c_str());
        return false;
    }

    if (!ReadRegistryFile(path, sizeof(manifest_size), manifest_size, registry))
    {
        return false;
    }

    u64 offset = sizeof(manifest_size) + manifest_size;

    for (const AssetRecord& record : registry.records)
    {
        offsets[record.id] = offset;
        offset += record.size;
    }

    return true;
}

u64 PackageAssetSource::GetSize(const AssetRecord& record)
{
    return record.size;
}

bool PackageAssetSource::Read(const AssetRecord& record, u64 offset, void* destination, u64 size)
{
    return ReadFile(path, offsets.at(record.id) + offset, destination, size);
}

std::filesystem::path PackageAssetSource::GetWatchDirectory() const
{
    return {};
}
