#include <Archive.h>

#include <cstring>

Archive& operator<<(Archive& archive, std::string& string)
{
    u32 length = static_cast<u32>(string.size());
    archive << length;

    if (archive.IsLoading())
    {
        string.resize(length);
    }

    archive.Serialize(string.data(), length);

    return archive;
}

MemoryReader::MemoryReader(std::span<const u8> buffer)
    : Archive(true)
    , buffer(buffer)
{
}

void MemoryReader::Serialize(void* data, u64 size)
{
    // Zero-fill on failure so the caller never reads uninitialized memory.
    if (is_error || size > buffer.size() - offset)
    {
        is_error = true;
        std::memset(data, 0, size);
        return;
    }

    std::memcpy(data, buffer.data() + offset, size);
    offset += size;
}

MemoryWriter::MemoryWriter(std::vector<u8>& buffer)
    : Archive(false)
    , buffer(buffer)
{
}

void MemoryWriter::Serialize(void* data, u64 size)
{
    const u8* bytes = static_cast<const u8*>(data);
    buffer.insert(buffer.end(), bytes, bytes + size);
}
