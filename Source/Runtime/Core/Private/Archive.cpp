#include <Archive.h>

#include <algorithm>

ArchiveWriter::ArchiveWriter(std::span<u8> buffer)
    : data(buffer.data())
    , capacity_bits(static_cast<u64>(buffer.size()) * 8)
{
}

ArchiveWriter::ArchiveWriter(std::vector<u8>& buffer)
    : data(buffer.data() + buffer.size())
    , capacity_bits(0)
    , storage(&buffer)
    , start(buffer.size())
{
}

ArchiveWriter::~ArchiveWriter()
{
    if (storage != nullptr)
    {
        Finish();
    }
}

bool ArchiveWriter::Grow(u64 bits)
{
    if (storage == nullptr)
    {
        return false;
    }

    const u64 needed = (bit_count + bits + 7) / 8;
    const u64 capacity = Math::Max(needed, Math::Max(capacity_bits / 8 * 2, u64(64)));

    storage->resize(start + capacity);
    data = storage->data() + start;
    capacity_bits = capacity * 8;

    return true;
}

void ArchiveWriter::WriteBytes(std::span<const u8> bytes)
{
    const u64 padding = (8 - bit_count % 8) % 8;
    const u64 needed = padding + static_cast<u64>(bytes.size()) * 8;

    if (is_error || (needed > capacity_bits - bit_count && !Grow(needed)))
    {
        is_error = true;
        return;
    }

    Align();

    size_t index = 0;

    while (index < bytes.size() && bit_count % 32 != 0)
    {
        WriteBits(bytes[index++], 8);
    }

    // On a word boundary nothing is held back, so whole words go straight to the buffer.
    const size_t words = (bytes.size() - index) / 4 * 4;

    if (words > 0)
    {
        std::memcpy(data + bit_count / 8, bytes.data() + index, words);
        bit_count += static_cast<u64>(words) * 8;
        index += words;
    }

    while (index < bytes.size())
    {
        WriteBits(bytes[index++], 8);
    }
}

std::span<const u8> ArchiveWriter::Finish()
{
    const u64 bytes = (bit_count + 7) / 8;
    const u32 pending_bytes = static_cast<u32>((bit_count % 32 + 7) / 8);

    if (pending_bytes > 0)
    {
        const u32 word = static_cast<u32>(scratch);
        std::memcpy(data + bit_count / 32 * 4, &word, pending_bytes);
    }

    if (storage != nullptr)
    {
        storage->resize(start + bytes);
        data = storage->data() + start;
        capacity_bits = bytes * 8;
    }

    return { data, bytes };
}

void ArchiveWriter::Rewind(Mark mark)
{
    ensure(mark.bits <= bit_count);

    if (mark.bits > bit_count)
    {
        return;
    }

    // A mark in a word that was already stored takes that word back.
    if (mark.bits / 32 < bit_count / 32)
    {
        u32 word = 0;
        std::memcpy(&word, data + mark.bits / 32 * 4, sizeof(word));
        scratch = word;
    }

    scratch &= ArchiveLowBits(static_cast<u32>(mark.bits % 32));
    bit_count = mark.bits;
    is_error = false;
}

ArchiveReader::ArchiveReader(std::span<const u8> buffer)
    : data(buffer.data())
    , size(buffer.size())
    , total_bits(static_cast<u64>(buffer.size()) * 8)
{
}

void ArchiveReader::ReadBytes(std::span<u8> bytes)
{
    Align();

    if (is_error || bytes.size() > (total_bits - bit_count) / 8)
    {
        is_error = true;

        if (!bytes.empty())
        {
            std::memset(bytes.data(), 0, bytes.size());
        }

        return;
    }

    if (!bytes.empty())
    {
        std::memcpy(bytes.data(), data + bit_count / 8, bytes.size());
        bit_count += static_cast<u64>(bytes.size()) * 8;
    }
}
