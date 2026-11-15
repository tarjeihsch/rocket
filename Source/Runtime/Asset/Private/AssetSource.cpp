#include "AssetSource.h"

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

LooseAssetSource::LooseAssetSource(std::filesystem::path root)
    : root(std::move(root))
{
}

bool LooseAssetSource::ReadRegistry(AssetRegistry& registry)
{
    const std::filesystem::path path = root / RegistryFile;

    std::error_code error;
    const u64 size = std::filesystem::file_size(path, error);

    std::vector<u8> data(error ? 0 : size);

    if (error || !ReadFile(path, 0, data.data(), data.size()))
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
