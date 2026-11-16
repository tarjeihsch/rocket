#pragma once

#include <vector>
#include <Assertion.h>
#include <CoreTypes.h>
#include <filesystem>
#include <fstream>
#include <span>

inline std::vector<uint8_t> LoadFile(const char* path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    ensure(file, "Failed to load file %s", path);

    std::streamsize file_size = file.tellg();
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> buffer(file_size);
    file.read(reinterpret_cast<char*>(buffer.data()), file_size);

    return buffer;
}

inline void SaveFile(const char* path, const std::vector<uint8_t>& data)
{
    std::ofstream file(path, std::ios::binary);
    ensure(file);

    file.write(reinterpret_cast<const char*>(data.data()), data.size());
}

enum class SaveResult : u8
{
    Failed,
    Written,
    Unchanged
};

SaveResult SaveFileAtomic(const std::filesystem::path& path, std::span<const u8> data);

// Reads the whole file, and returns false instead of failing when it cannot.
bool TryLoadFile(const std::filesystem::path& path, std::vector<u8>& data);
