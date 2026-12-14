// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <algorithm>
#include <assert.h>
#include <bit>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "Archive.h"

namespace
{
    // A buffer between guard bytes, which no stream may change.
    struct GuardedBuffer
    {
        static constexpr u8 Guard = 0xCD;
        static constexpr size_t GuardSize = 16;

        std::vector<u8> memory;
        size_t size;

        explicit GuardedBuffer(size_t size, u8 fill = 0)
            : memory(size + 2 * GuardSize, Guard)
            , size(size)
        {
            std::fill_n(memory.begin() + GuardSize, size, fill);
        }

        std::span<u8> Span()
        {
            return { memory.data() + GuardSize, size };
        }

        bool AreGuardsIntact() const
        {
            for (size_t index = 0; index < GuardSize; ++index)
            {
                if (memory[index] != Guard || memory[GuardSize + size + index] != Guard)
                {
                    return false;
                }
            }

            return true;
        }
    };

    struct Field
    {
        u32 value;
        u32 bits;
    };

    Field RandomField(std::mt19937& random)
    {
        const u32 bits = random() % 32 + 1;
        const u32 value = static_cast<u32>(random() & ArchiveLowBits(bits));

        return { value, bits };
    }

    // Writes runs of up to 32 bits until the count is written.
    std::vector<Field> WriteRandomBits(ArchiveWriter& writer, std::mt19937& random, u32 bit_count)
    {
        std::vector<Field> fields;

        while (bit_count > 0)
        {
            Field field = RandomField(random);
            field.bits = std::min(field.bits, bit_count);
            field.value &= static_cast<u32>(ArchiveLowBits(field.bits));

            writer.WriteBits(field.value, field.bits);
            fields.push_back(field);
            bit_count -= field.bits;
        }

        return fields;
    }

    void ReadFields(ArchiveReader& reader, const std::vector<Field>& fields)
    {
        for (const Field& field : fields)
        {
            assert(reader.ReadBits(field.bits) == field.value);
        }
    }
}

static void TestRoundTrip()
{
    std::mt19937 random(1);

    for (u32 run = 0; run < 2000; ++run)
    {
        std::vector<u8> buffer(64);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        std::vector<Field> fields;

        while (true)
        {
            const Field field = RandomField(random);

            if (field.bits > writer.GetBitsAvailable())
            {
                break;
            }

            writer.WriteBits(field.value, field.bits);
            fields.push_back(field);
        }

        assert(!writer.IsError());

        const std::span<const u8> bytes = writer.Finish();
        assert(bytes.size() == (writer.GetBitsWritten() + 7) / 8);

        ArchiveReader reader(bytes);
        ReadFields(reader, fields);
        assert(!reader.IsError());
        assert(reader.GetBitsRead() == writer.GetBitsWritten());

        // What is left of the last byte reads as zeros.
        if (reader.GetBitsRemaining() > 0)
        {
            assert(reader.ReadBits(reader.GetBitsRemaining()) == 0);
        }
    }
}

static void TestBools()
{
    std::vector<u8> buffer(2);
    ArchiveWriter writer{ std::span<u8>(buffer) };
    const bool values[] = { true, false, false, true, true, true, false, true, false, true };

    for (const bool value : values)
    {
        writer.WriteBool(value);
    }

    ArchiveReader reader(writer.Finish());

    for (const bool value : values)
    {
        assert(reader.ReadBool() == value);
    }

    assert(!reader.IsError());
}

// Every length from empty to past a few words, filled until a write no longer fits.
static void TestBufferSizes()
{
    std::mt19937 random(2);

    for (size_t size = 0; size <= 17; ++size)
    {
        for (u32 run = 0; run < 200; ++run)
        {
            GuardedBuffer buffer(size);
            ArchiveWriter writer(buffer.Span());
            std::vector<Field> fields;

            while (true)
            {
                const Field field = RandomField(random);
                const bool fits = field.bits <= writer.GetBitsAvailable();

                writer.WriteBits(field.value, field.bits);

                if (!fits)
                {
                    break;
                }

                fields.push_back(field);
            }

            assert(writer.IsError());

            const std::span<const u8> bytes = writer.Finish();
            assert(bytes.size() <= size);
            assert(buffer.AreGuardsIntact());

            ArchiveReader reader(bytes);
            ReadFields(reader, fields);
            assert(!reader.IsError());
        }

        // A full buffer reads back as ones, never as the guards around it.
        GuardedBuffer ones(size, 0xFF);
        ArchiveReader reader(ones.Span());

        while (reader.GetBitsRemaining() > 0)
        {
            const u32 bits = std::min<u32>(random() % 32 + 1, reader.GetBitsRemaining());
            assert(reader.ReadBits(bits) == ArchiveLowBits(bits));
        }

        assert(!reader.IsError());
        assert(reader.ReadBits(1) == 0);
        assert(reader.IsError());
        assert(ones.AreGuardsIntact());
    }
}

static void TestWriterOverflow()
{
    // Exactly to capacity, then one bit more.
    {
        GuardedBuffer buffer(4);
        ArchiveWriter writer(buffer.Span());

        writer.WriteBits(0x7FFFFFFF, 31);
        writer.WriteBits(1, 1);
        assert(!writer.IsError());
        assert(writer.GetBitsAvailable() == 0);

        writer.WriteBits(1, 1);
        assert(writer.IsError());
        assert(writer.GetBitsWritten() == 32);

        const std::span<const u8> bytes = writer.Finish();
        assert(bytes.size() == 4);

        for (const u8 byte : bytes)
        {
            assert(byte == 0xFF);
        }

        assert(buffer.AreGuardsIntact());
    }

    // A write that does not fit writes nothing, and nothing after it is written either.
    {
        GuardedBuffer buffer(5);
        ArchiveWriter writer(buffer.Span());

        writer.WriteBits(0x2AAAAAAA, 30);
        writer.WriteBits(0xFFFF, 16);
        assert(writer.IsError());
        assert(writer.GetBitsWritten() == 30);

        writer.WriteBits(1, 1);
        assert(writer.GetBitsWritten() == 30);

        const std::span<const u8> bytes = writer.Finish();
        assert(bytes.size() == 4);

        ArchiveReader reader(bytes);
        assert(reader.ReadBits(30) == 0x2AAAAAAA);
        assert(reader.ReadBits(2) == 0);
        assert(buffer.AreGuardsIntact());
    }
}

static void TestReaderErrors()
{
    const u8 bytes[] = { 0xFF, 0xFF, 0xFF };
    ArchiveReader reader(bytes);

    assert(reader.ReadBits(20) == 0xFFFFF);
    assert(reader.ReadBits(8) == 0);
    assert(reader.IsError());
    assert(reader.GetBitsRead() == 20);

    // Sticky: even what is left reads as zero.
    assert(reader.ReadBits(4) == 0);
    assert(reader.ReadBool() == false);
    assert(reader.IsError());

    ArchiveReader checked(bytes);
    assert(checked.Check(true));
    assert(!checked.IsError());
    assert(!checked.Check(false));
    assert(checked.IsError());
    assert(checked.ReadBits(8) == 0);
}

static void TestAlign()
{
    std::vector<u8> buffer(4);
    ArchiveWriter writer{ std::span<u8>(buffer) };

    writer.WriteBits(1, 1);
    writer.Align();
    assert(writer.GetBitsWritten() == 8);

    writer.Align();
    assert(writer.GetBitsWritten() == 8);

    writer.WriteBits(0xAB, 8);

    const std::span<const u8> bytes = writer.Finish();
    assert(bytes.size() == 2 && bytes[0] == 0x01 && bytes[1] == 0xAB);

    ArchiveReader reader(bytes);
    assert(reader.ReadBits(1) == 1);
    reader.Align();
    assert(!reader.IsError());
    assert(reader.ReadBits(8) == 0xAB);

    const u8 malformed[] = { 0x03, 0xAB };
    ArchiveReader padded(malformed);
    assert(padded.ReadBits(1) == 1);
    padded.Align();
    assert(padded.IsError());
}

static void TestRewind()
{
    std::mt19937 random(3);

    for (u32 prefix = 0; prefix <= 100; ++prefix)
    {
        for (u32 run = 0; run < 20; ++run)
        {
            const u32 discarded = random() % 101;
            const u32 suffix = random() % 101;
            const u32 seed = random();

            std::vector<u8> rewound_buffer(64);
            ArchiveWriter rewound{ std::span<u8>(rewound_buffer) };

            std::mt19937 prefix_random(seed);
            WriteRandomBits(rewound, prefix_random, prefix);

            const ArchiveWriter::Mark mark = rewound.GetMark();
            WriteRandomBits(rewound, random, discarded);
            rewound.Rewind(mark);
            assert(rewound.GetBitsWritten() == prefix);

            std::mt19937 suffix_random(seed + 1);
            WriteRandomBits(rewound, suffix_random, suffix);

            std::vector<u8> fresh_buffer(64);
            ArchiveWriter fresh{ std::span<u8>(fresh_buffer) };

            std::mt19937 fresh_prefix_random(seed);
            WriteRandomBits(fresh, fresh_prefix_random, prefix);

            std::mt19937 fresh_suffix_random(seed + 1);
            WriteRandomBits(fresh, fresh_suffix_random, suffix);

            const std::span<const u8> a = rewound.Finish();
            const std::span<const u8> b = fresh.Finish();
            assert(std::ranges::equal(a, b));
        }
    }

    // Rewinding past a write that overflowed takes the error away with it.
    std::vector<u8> buffer(8);
    ArchiveWriter writer{ std::span<u8>(buffer) };

    writer.WriteBits(0xABCDE, 20);
    writer.WriteBits(0xABCDE, 20);

    const ArchiveWriter::Mark mark = writer.GetMark();
    writer.WriteBits(0xFFFFFFFF, 32);
    assert(writer.IsError());

    writer.Rewind(mark);
    assert(!writer.IsError());

    writer.WriteBits(0x123456, 24);
    assert(!writer.IsError());

    ArchiveReader reader(writer.Finish());
    assert(reader.ReadBits(20) == 0xABCDE);
    assert(reader.ReadBits(20) == 0xABCDE);
    assert(reader.ReadBits(24) == 0x123456);
}

static void TestBytes()
{
    std::mt19937 random(4);

    for (u32 offset = 0; offset <= 40; ++offset)
    {
        for (size_t size = 0; size <= 20; ++size)
        {
            std::vector<u8> payload(size);

            for (u8& byte : payload)
            {
                byte = static_cast<u8>(random());
            }

            GuardedBuffer buffer(64);
            ArchiveWriter writer(buffer.Span());

            const std::vector<Field> head = WriteRandomBits(writer, random, offset);
            writer.WriteBytes(payload);
            writer.WriteBits(0x15, 5);
            assert(!writer.IsError());
            assert(writer.GetBitsWritten() == (offset + 7) / 8 * 8 + size * 8 + 5);

            const std::span<const u8> bytes = writer.Finish();
            assert(buffer.AreGuardsIntact());

            ArchiveReader reader(bytes);
            ReadFields(reader, head);

            std::vector<u8> read(size);
            reader.ReadBytes(read);
            assert(read == payload);
            assert(reader.ReadBits(5) == 0x15);
            assert(!reader.IsError());
        }
    }

    // Bytes that do not fit write nothing, not even the padding.
    {
        GuardedBuffer buffer(10);
        ArchiveWriter writer(buffer.Span());
        const u8 payload[10] = {};

        writer.WriteBits(5, 3);
        writer.WriteBytes(payload);
        assert(writer.IsError());
        assert(writer.GetBitsWritten() == 3);
        assert(buffer.AreGuardsIntact());
    }

    // Bytes past the end of a reader come back as zeros.
    {
        const u8 bytes[] = { 0x01, 0x22, 0x33 };
        ArchiveReader reader(bytes);

        reader.ReadBits(1);

        u8 read[4] = { 0xEE, 0xEE, 0xEE, 0xEE };
        reader.ReadBytes(read);
        assert(reader.IsError());

        for (const u8 byte : read)
        {
            assert(byte == 0);
        }
    }

    // Empty spans are a no-op, even on an empty buffer.
    {
        ArchiveWriter writer(std::span<u8>{});
        writer.WriteBytes({});
        assert(!writer.IsError());
        assert(writer.Finish().empty());

        ArchiveReader reader(std::span<const u8>{});
        reader.ReadBytes({});
        assert(!reader.IsError());
        assert(reader.ReadBits(1) == 0);
        assert(reader.IsError());
    }
}

namespace
{
    enum class Mode : u16
    {
        Off,
        On = 300
    };

    struct Pose
    {
        Vector3 position;
        Quaternion rotation;
        bool grounded = false;
    };

    struct Track
    {
        std::vector<u16> laps;
        std::string name;
        u8 id = 0;

        static void Serialize(auto& archive, auto& track)
        {
            archive.Serialize(Bounded(track.laps, 16));
            archive.Serialize(Bounded(track.name, 32));
            archive.Serialize(track.id);
        }
    };
}

template<>
struct Serializer<Pose>
{
    static constexpr u32 MaxBits = 3 * 32 + 4 * 32 + 1;

    static void Serialize(auto& archive, auto& pose)
    {
        archive.Serialize(pose.position);
        archive.Serialize(pose.rotation);
        archive.Serialize(pose.grounded);
    }
};

static_assert(GetMaxBits<bool>() == 1);
static_assert(GetMaxBits<u8>() == 8);
static_assert(GetMaxBits<i8>() == 8);
static_assert(GetMaxBits<u16>() == 16);
static_assert(GetMaxBits<i16>() == 16);
static_assert(GetMaxBits<u32>() == 32);
static_assert(GetMaxBits<i32>() == 32);
static_assert(GetMaxBits<u64>() == 64);
static_assert(GetMaxBits<i64>() == 64);
static_assert(GetMaxBits<float>() == 32);
static_assert(GetMaxBits<double>() == 64);
static_assert(GetMaxBits<Mode>() == 16);
static_assert(GetMaxBits<Vector2>() == 64);
static_assert(GetMaxBits<Vector3>() == 96);
static_assert(GetMaxBits<Vector4>() == 128);
static_assert(GetMaxBits<Quaternion>() == 128);
static_assert(GetMaxBits<std::array<i16, 5>>() == 80);
static_assert(GetMaxBits<std::array<Vector2, 3>>() == 192);
static_assert(GetMaxBits<u32, Encoding::VarUInt>() == 37);
static_assert(GetMaxBits<u64, Encoding::VarUInt>() == 70);
static_assert(GetMaxBits<std::array<u32, 4>, Encoding::VarUInt>() == 148);
static_assert(GetMaxBits<Pose>() == 225);
static_assert(GetMaxBits<std::array<Pose, 2>>() == 450);
static_assert(GetMaxBits<Track>() == ArchiveUnbounded);
static_assert(GetMaxBits<std::array<Track, 2>>() == ArchiveUnbounded);

namespace
{
    template<typename T>
    bool IsBitwiseEqual(const T& a, const T& b)
    {
        return std::memcmp(&a, &b, sizeof(T)) == 0;
    }

    // Writes the value with <<, checks its size, and reads it back with >>.
    template<typename T>
    T RoundTrip(const T& value, u32 expected_bits)
    {
        std::vector<u8> buffer(256);
        ArchiveWriter writer{ std::span<u8>(buffer) };

        writer << value;
        assert(!writer.IsError());
        assert(writer.GetBitsWritten() == expected_bits);

        ArchiveReader reader(writer.Finish());
        T read{};

        reader >> read;
        assert(!reader.IsError());
        assert(reader.GetBitsRemaining() < 8);

        return read;
    }

    template<typename T>
    void CheckIntegers()
    {
        constexpr u32 bits = static_cast<u32>(sizeof(T) * 8);
        const T values[] = { std::numeric_limits<T>::min(), std::numeric_limits<T>::max(), T(0), T(1), static_cast<T>(-1) };

        for (const T value : values)
        {
            assert(RoundTrip(value, bits) == value);
        }
    }

    template<typename T>
    void CheckFloats()
    {
        using Limits = std::numeric_limits<T>;
        const T values[] = { T(0), -T(0), T(1.5), -T(1234.5678), Limits::denorm_min(), Limits::min(), Limits::max(), Limits::lowest(), Limits::epsilon() };

        for (const T value : values)
        {
            assert(IsBitwiseEqual(RoundTrip(value, static_cast<u32>(sizeof(T) * 8)), value));
        }
    }

    // Bits that are not a finite value, read as one.
    template<typename T, typename Bits>
    void CheckNonFinite(Bits bits)
    {
        std::vector<u8> buffer(8);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer.WriteBits64(bits, static_cast<u32>(sizeof(T) * 8));

        ArchiveReader reader(writer.Finish());
        T value = T(1);

        reader >> value;
        assert(reader.IsError());
        assert(value == T(0));
    }
}

static void TestBits64()
{
    std::mt19937_64 random(5);
    std::vector<u8> buffer(1024);
    ArchiveWriter writer{ std::span<u8>(buffer) };
    std::vector<std::pair<u64, u32>> fields;

    while (writer.GetBitsAvailable() >= 64)
    {
        const u32 bits = static_cast<u32>(random() % 64 + 1);
        const u64 value = bits == 64 ? random() : random() & ((1ull << bits) - 1);

        writer.WriteBits64(value, bits);
        fields.emplace_back(value, bits);
    }

    ArchiveReader reader(writer.Finish());

    for (const auto& [value, bits] : fields)
    {
        assert(reader.ReadBits64(bits) == value);
    }

    assert(!reader.IsError());

    // Wide values are written whole or not at all.
    std::vector<u8> small(6);
    ArchiveWriter partial{ std::span<u8>(small) };
    partial.WriteBits(1, 1);
    partial.WriteBits64((1ull << 48) - 1, 48);
    assert(partial.IsError());
    assert(partial.GetBitsWritten() == 1);

    const u8 bytes[] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    ArchiveReader short_reader(bytes);
    assert(short_reader.ReadBits64(41) == 0);
    assert(short_reader.IsError());
    assert(short_reader.GetBitsRead() == 0);
}

static void TestBuiltins()
{
    assert(RoundTrip(true, 1) == true);
    assert(RoundTrip(false, 1) == false);

    CheckIntegers<u8>();
    CheckIntegers<i8>();
    CheckIntegers<u16>();
    CheckIntegers<i16>();
    CheckIntegers<u32>();
    CheckIntegers<i32>();
    CheckIntegers<u64>();
    CheckIntegers<i64>();

    CheckFloats<float>();
    CheckFloats<double>();

    CheckNonFinite<float>(std::bit_cast<u32>(std::numeric_limits<float>::infinity()));
    CheckNonFinite<float>(std::bit_cast<u32>(-std::numeric_limits<float>::infinity()));
    CheckNonFinite<float>(std::bit_cast<u32>(std::numeric_limits<float>::quiet_NaN()));
    CheckNonFinite<double>(std::bit_cast<u64>(std::numeric_limits<double>::infinity()));
    CheckNonFinite<double>(std::bit_cast<u64>(std::numeric_limits<double>::quiet_NaN()));

    assert(RoundTrip(Mode::On, 16) == Mode::On);
    assert(RoundTrip(Mode::Off, 16) == Mode::Off);

    const Vector2 vector2(1.0f, -2.0f);
    const Vector3 vector3(0.25f, -1000.0f, 3.5f);
    const Vector4 vector4(1.0f, 2.0f, 3.0f, -4.0f);
    const Quaternion rotation(0.5f, -0.5f, 0.5f, -0.5f);

    assert(IsBitwiseEqual(RoundTrip(vector2, 64), vector2));
    assert(IsBitwiseEqual(RoundTrip(vector3, 96), vector3));
    assert(IsBitwiseEqual(RoundTrip(vector4, 128), vector4));
    assert(IsBitwiseEqual(RoundTrip(rotation, 128), rotation));

    const std::array<i16, 5> shorts = { -32768, -1, 0, 1, 32767 };
    assert(RoundTrip(shorts, 80) == shorts);

    const std::array<Vector2, 3> points = { Vector2(1.0f, 2.0f), Vector2(-3.0f, 4.0f), Vector2(0.0f, -0.5f) };
    assert(IsBitwiseEqual(RoundTrip(points, 192), points));
}

static void TestVarUInt()
{
    const u32 values[] = { 0, 1, 2, 3, 7, 8, 255, 256, 1u << 31, 0xFFFFFFFFu };

    for (const u32 value : values)
    {
        std::vector<u8> buffer(8);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer.Serialize(value, Encoding::VarUInt{});

        const u32 significant = value == 0 ? 1 : static_cast<u32>(std::bit_width(value));
        assert(writer.GetBitsWritten() == 5 + significant);

        ArchiveReader reader(writer.Finish());
        u32 read = 0;
        reader.Serialize(read, Encoding::VarUInt{});
        assert(read == value);
        assert(!reader.IsError());
    }

    const u64 wide[] = { 0, 1, 1ull << 40, ~0ull };

    for (const u64 value : wide)
    {
        std::vector<u8> buffer(16);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer.Serialize(value, Encoding::VarUInt{});

        const u32 significant = value == 0 ? 1 : static_cast<u32>(std::bit_width(value));
        assert(writer.GetBitsWritten() == 6 + significant);

        ArchiveReader reader(writer.Finish());
        u64 read = 0;
        reader.Serialize(read, Encoding::VarUInt{});
        assert(read == value);
        assert(!reader.IsError());
    }

    // An array of them takes the encoding for each element.
    const std::array<u32, 4> counts = { 0, 5, 1u << 20, 2 };
    std::vector<u8> buffer(32);
    ArchiveWriter writer{ std::span<u8>(buffer) };
    writer.Serialize(counts, Encoding::VarUInt{});
    assert(writer.GetBitsWritten() == 6 + 8 + 26 + 7);

    ArchiveReader reader(writer.Finish());
    std::array<u32, 4> read = {};
    reader.Serialize(read, Encoding::VarUInt{});
    assert(read == counts);

    // A value with more bits than it needs has another, shorter form, so it is malformed.
    std::vector<u8> padded_buffer(4);
    ArchiveWriter padded{ std::span<u8>(padded_buffer) };
    padded.WriteBits(4, 5);
    padded.WriteBits(1, 5);

    ArchiveReader padded_reader(padded.Finish());
    u32 value = 9;
    padded_reader.Serialize(value, Encoding::VarUInt{});
    assert(padded_reader.IsError());
    assert(value == 0);
}

static void TestUserTypes()
{
    Pose pose;
    pose.position = Vector3(1.0f, 2.0f, 3.0f);
    pose.rotation = Quaternion(0.0f, 1.0f, 0.0f, 0.0f);
    pose.grounded = true;

    const Pose read = RoundTrip(pose, 225);
    assert(IsBitwiseEqual(read.position, pose.position));
    assert(IsBitwiseEqual(read.rotation, pose.rotation));
    assert(read.grounded);

    const std::array<Pose, 2> poses = { pose, Pose{} };
    const std::array<Pose, 2> read_poses = RoundTrip(poses, 450);
    assert(read_poses[0].grounded && !read_poses[1].grounded);

    Track track;
    track.laps = { 61000, 59000, 58500 };
    track.name = "Harbour";
    track.id = 7;

    // An 8-bit count and the 3 laps whole, then a 9-bit length, the 7 bytes from the next byte, and the id.
    const Track read_track = RoundTrip(track, 8 + 48 + 9 + 7 + 56 + 8);

    assert(read_track.laps == track.laps);
    assert(read_track.name == track.name);
    assert(read_track.id == 7);
}

static void TestStrings()
{
    const std::string texts[] = { "", "a", "hello", std::string(200, 'x') };

    for (const std::string& text : texts)
    {
        std::vector<u8> buffer(256);
        ArchiveWriter writer{ std::span<u8>(buffer) };

        writer.WriteBits(5, 3);
        writer << Bounded(text, 200);
        writer.WriteBits(0x11, 5);
        assert(!writer.IsError());

        ArchiveReader reader(writer.Finish());
        std::string read = "stale";

        assert(reader.ReadBits(3) == 5);
        reader >> Bounded(read, 200);
        assert(reader.ReadBits(5) == 0x11);
        assert(!reader.IsError());
        assert(read == text);
    }

    // A length past the limit is malformed, and nothing is allocated for it.
    {
        std::vector<u8> buffer(64);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer.Serialize(1000ull, Encoding::VarUInt{});

        ArchiveReader reader(writer.Finish());
        std::string read;
        const size_t capacity = read.capacity();

        reader >> Bounded(read, 64);
        assert(reader.IsError());
        assert(read.empty());
        assert(read.capacity() == capacity);
    }

    // So is a length within the limit that runs past the buffer.
    {
        std::vector<u8> buffer(16);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer.Serialize(40ull, Encoding::VarUInt{});
        writer.Align();
        writer.WriteBits(0x41414141, 32);

        ArchiveReader reader(writer.Finish());
        std::string read = "stale";

        reader >> Bounded(read, 64);
        assert(reader.IsError());
        assert(read.empty());
    }
}

static void TestArrays()
{
    const std::vector<u16> counts[] = { {}, { 1 }, { 1, 2, 3, 65535 } };

    for (const std::vector<u16>& values : counts)
    {
        std::vector<u8> buffer(64);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer << Bounded(values, 4);

        ArchiveReader reader(writer.Finish());
        std::vector<u16> read = { 9, 9, 9, 9, 9, 9 };
        reader >> Bounded(read, 4);
        assert(!reader.IsError());
        assert(read == values);
    }

    // Elements in an encoding of their own.
    {
        const std::vector<u32> values = { 0, 5, 1u << 20 };
        std::vector<u8> buffer(64);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer << Bounded(values, 8, Encoding::VarUInt{});
        assert(writer.GetBitsWritten() == 8 + 6 + 8 + 26);

        ArchiveReader reader(writer.Finish());
        std::vector<u32> read;
        reader >> Bounded(read, 8, Encoding::VarUInt{});
        assert(read == values);
    }

    // A count past the limit is malformed, and nothing is allocated for it.
    {
        std::vector<u8> buffer(64);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer.Serialize(100000ull, Encoding::VarUInt{});

        ArchiveReader reader(writer.Finish());
        std::vector<u16> read;
        reader >> Bounded(read, 16);
        assert(reader.IsError());
        assert(read.empty() && read.capacity() == 0);
    }

    // Elements cut short leave the array empty.
    {
        std::vector<u8> buffer(64);
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer.Serialize(3ull, Encoding::VarUInt{});
        writer.WriteBits(0xFFFF, 16);

        ArchiveReader reader(writer.Finish());
        std::vector<u16> read;
        reader >> Bounded(read, 16);
        assert(reader.IsError());
        assert(read.empty());
    }
}

static void TestGrowingWriter()
{
    // Appends after what the vector holds, and grows past any first size.
    std::vector<u8> data = { 0xAA, 0xBB };
    std::mt19937 random(6);
    std::vector<Field> fields;

    {
        ArchiveWriter writer(data);

        for (u32 index = 0; index < 5000; ++index)
        {
            const Field field = RandomField(random);
            writer.WriteBits(field.value, field.bits);
            fields.push_back(field);
        }

        assert(!writer.IsError());

        const std::span<const u8> bytes = writer.Finish();
        assert(data.size() == 2 + bytes.size());
        assert(bytes.data() == data.data() + 2);

        // Finish can be called again, and writing goes on after it.
        writer.Finish();
        assert(data.size() == 2 + bytes.size());
        writer.WriteBits(0x5, 3);
    }

    assert(data[0] == 0xAA && data[1] == 0xBB);

    ArchiveReader reader(std::span<const u8>(data).subspan(2));
    ReadFields(reader, fields);
    assert(reader.ReadBits(3) == 0x5);
    assert(!reader.IsError());

    // Bytes that need it grow the vector at once.
    std::vector<u8> large(3 * 1024 * 1024);

    for (size_t index = 0; index < large.size(); ++index)
    {
        large[index] = static_cast<u8>(index * 7);
    }

    std::vector<u8> file;
    {
        ArchiveWriter writer(file);
        writer.WriteBits(1, 1);
        writer << large;
    }

    ArchiveReader large_reader(file);
    std::vector<u8> read;
    assert(large_reader.ReadBits(1) == 1);
    large_reader >> read;
    assert(!large_reader.IsError());
    assert(read == large);

    // Rewinding works on a vector too, and the destructor leaves the vector at what is kept.
    std::vector<u8> rewound;
    {
        ArchiveWriter writer(rewound);
        writer.WriteBits(0xABCD, 16);

        const ArchiveWriter::Mark mark = writer.GetMark();
        writer.WriteBits64(~0ull, 64);
        writer.Rewind(mark);
        writer.WriteBits(0x1, 4);
    }

    assert(rewound.size() == 3 && rewound[0] == 0xCD && rewound[1] == 0xAB && rewound[2] == 0x01);
}

namespace
{
    struct Vertex
    {
        float position[3];
        u16 material;
    };

    struct Mount
    {
        u64 part = 0;
        Vector3 position;
        bool steer = false;

        static void Serialize(auto& archive, auto& mount)
        {
            archive.Serialize(mount.part);
            archive.Serialize(mount.position);
            archive.Serialize(mount.steer);
        }
    };

    struct Car
    {
        std::string name;
        std::vector<Mount> mounts;
        std::vector<Vertex> hull;
        std::vector<u64> links;
        std::array<float, 3> tint = {};

        static void Serialize(auto& archive, auto& car)
        {
            u32 version = 7;
            archive.Serialize(version);

            if (!archive.Check(version == 7))
            {
                return;
            }

            if constexpr (IsLoading<decltype(archive)>)
            {
                car.links.clear();
            }

            archive.Serialize(car.name);
            archive.Serialize(car.mounts);
            archive.Serialize(car.hull, Encoding::Raw{});
            archive.Serialize(car.links);
            archive.Serialize(car.tint);
        }
    };
}

static void TestFiles()
{
    Car car;
    car.name = "Rally";
    car.mounts = { { 11, Vector3(1.0f, 0.0f, -1.0f), true }, { 12, Vector3(-1.0f, 0.0f, -1.0f), false } };
    car.hull = { { { 1.0f, 2.0f, 3.0f }, 4 }, { { -1.0f, -2.0f, -3.0f }, 5 } };
    car.links = { 1, 2, 3 };
    car.tint = { 0.5f, 0.25f, 1.0f };

    std::vector<u8> data;
    {
        ArchiveWriter writer(data);
        writer << car;
        assert(!writer.IsError());
    }

    Car read;
    read.links = { 99 };

    ArchiveReader reader(data);
    reader >> read;
    assert(!reader.IsError());
    assert(read.name == car.name && read.links == car.links && read.tint == car.tint);
    assert(read.mounts.size() == 2 && read.mounts[0].part == 11 && read.mounts[0].steer && !read.mounts[1].steer);
    assert(IsBitwiseEqual(read.mounts[1].position, car.mounts[1].position));
    assert(read.hull.size() == 2 && std::memcmp(read.hull.data(), car.hull.data(), sizeof(Vertex) * 2) == 0);

    // Every cut of the file is refused, and never reads past it.
    for (size_t size = 0; size < data.size(); ++size)
    {
        Car cut;
        ArchiveReader cut_reader(std::span<const u8>(data.data(), size));
        cut_reader >> cut;
        assert(cut_reader.IsError());
    }

    // So is a file of another version.
    std::vector<u8> foreign = data;
    foreign[0] ^= 1;
    Car refused;
    ArchiveReader foreign_reader(foreign);
    foreign_reader >> refused;
    assert(foreign_reader.IsError());

    // Raw values and C arrays.
    const Vertex vertex = { { 7.0f, 8.0f, 9.0f }, 10 };
    const float weights[4] = { 0.1f, 0.2f, 0.3f, 0.4f };
    std::vector<u8> raw;
    {
        ArchiveWriter writer(raw);
        writer.WriteBits(1, 1);
        writer.Serialize(vertex, Encoding::Raw{});
        writer << weights;
        assert(writer.GetBitsWritten() == 8 + sizeof(Vertex) * 8 + 4 * 32);
    }

    Vertex read_vertex = {};
    float read_weights[4] = {};
    ArchiveReader raw_reader(raw);
    raw_reader.ReadBits(1);
    raw_reader.Serialize(read_vertex, Encoding::Raw{});
    raw_reader >> read_weights;
    assert(!raw_reader.IsError());
    assert(std::memcmp(&read_vertex, &vertex, sizeof(Vertex)) == 0);
    assert(std::memcmp(read_weights, weights, sizeof(weights)) == 0);

    static_assert(GetMaxBits<float[4]>() == 128);
    static_assert(GetMaxBits<Vertex, Encoding::Raw>() == sizeof(Vertex) * 8 + 7);
    static_assert(GetMaxBits<Mount>() == ArchiveUnbounded);

    // A vector count past what the rest of the buffer holds is refused before it allocates.
    std::vector<u8> huge;
    {
        ArchiveWriter writer(huge);
        writer.Serialize(u64(1) << 40, Encoding::VarUInt{});
    }

    std::vector<u64> never;
    ArchiveReader huge_reader(huge);
    huge_reader >> never;
    assert(huge_reader.IsError() && never.capacity() == 0);

    std::vector<Mount> never_mounts;
    ArchiveReader huge_mounts(huge);
    huge_mounts >> never_mounts;
    assert(huge_mounts.IsError() && never_mounts.capacity() == 0);
}

int main()
{
    TestRoundTrip();
    TestBools();
    TestBufferSizes();
    TestWriterOverflow();
    TestReaderErrors();
    TestAlign();
    TestRewind();
    TestBytes();
    TestBits64();
    TestBuiltins();
    TestVarUInt();
    TestUserTypes();
    TestStrings();
    TestArrays();
    TestGrowingWriter();
    TestFiles();

    std::printf("All archive tests passed\n");
    return 0;
}
