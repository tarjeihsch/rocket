#include "Utils/File.h"

#include <algorithm>
#include <chrono>
#include <system_error>
#include <thread>

#include <Log.h>

#if defined(_WIN32)
#include <Windows.h>
#else
#include <cstdlib>
#endif

static constexpr u32 RenameAttempts = 20;
static constexpr std::chrono::milliseconds RenameRetryDelay(50);

bool TryLoadFile(const std::filesystem::path& path, std::vector<u8>& data)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);

    if (!file)
    {
        return false;
    }

    data.resize(static_cast<size_t>(file.tellg()));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));

    return static_cast<bool>(file);
}

std::filesystem::path GetUserDirectory(std::string_view app)
{
#if defined(_WIN32)
    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    std::wstring base(size, L'\0');
    base.resize(GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), size));

    return std::filesystem::path(base) / std::filesystem::path(app);
#else
    const char* config = std::getenv("XDG_CONFIG_HOME");

    if (config != nullptr && *config != '\0')
    {
        return std::filesystem::path(config) / std::filesystem::path(app);
    }

    const char* home = std::getenv("HOME");

    return std::filesystem::path(home != nullptr ? home : "") / ".config" / std::filesystem::path(app);
#endif
}

static bool HasContents(const std::filesystem::path& path, std::span<const u8> data)
{
    std::error_code error;
    std::vector<u8> existing;

    return std::filesystem::file_size(path, error) == data.size() && !error && TryLoadFile(path, existing) && std::ranges::equal(existing, data);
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
