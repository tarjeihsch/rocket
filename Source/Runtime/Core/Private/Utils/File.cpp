#include "Utils/File.h"

#include <algorithm>
#include <chrono>
#include <system_error>
#include <thread>

#include <Log.h>

static constexpr u32 RenameAttempts = 20;
static constexpr std::chrono::milliseconds RenameRetryDelay(50);

static bool HasContents(const std::filesystem::path& path, std::span<const u8> data)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);

    if (!file || static_cast<u64>(file.tellg()) != data.size())
    {
        return false;
    }

    file.seekg(0, std::ios::beg);

    std::vector<u8> existing(data.size());
    file.read(reinterpret_cast<char*>(existing.data()), static_cast<std::streamsize>(existing.size()));

    return file && std::ranges::equal(existing, data);
}

SaveResult SaveFileAtomic(const std::filesystem::path& path, std::span<const u8> data)
{
    std::error_code error;

    if (path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path(), error);
    }

    if (HasContents(path, data))
    {
        return SaveResult::Unchanged;
    }

    std::filesystem::path temporary = path;
    temporary += ".tmp";

    {
        std::ofstream file(temporary, std::ios::binary);
        file.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        file.close();

        if (!file)
        {
            Log::Error("[File] Failed to write %s\n", temporary.string().c_str());
            std::filesystem::remove(temporary, error);
            return SaveResult::Failed;
        }
    }

    for (u32 attempt = 0; attempt < RenameAttempts; ++attempt)
    {
        std::filesystem::rename(temporary, path, error);

        if (!error)
        {
            return SaveResult::Written;
        }

        std::this_thread::sleep_for(RenameRetryDelay);
    }

    Log::Error("[File] Failed to replace %s: %s\n", path.string().c_str(), error.message().c_str());
    std::filesystem::remove(temporary, error);

    return SaveResult::Failed;
}
