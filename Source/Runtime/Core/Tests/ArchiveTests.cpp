// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <algorithm>
#include <array>
#include <assert.h>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <vector>

#include "Archive.h"

#if RK_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#elif RK_PLATFORM_LINUX
#include <sys/mman.h>
#include <unistd.h>
#endif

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
            field.bits = Math::Min(field.bits, bit_count);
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
            const u32 bits = Math::Min(static_cast<u32>(random() % 32 + 1), static_cast<u32>(reader.GetBitsRemaining()));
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
        writer.Serialize(u64(1000), Encoding::VarUInt{});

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
        writer.Serialize(u64(40), Encoding::VarUInt{});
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
        writer.Serialize(u64(100000), Encoding::VarUInt{});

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
        writer.Serialize(u64(3), Encoding::VarUInt{});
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

namespace
{
    enum class Gear : u8
    {
        Reverse,
        Neutral,
        First,
        Second,
        Third,
    };

    enum class Offset : i16
    {
        Low = -300,
        High = 300,
    };

    struct Sample
    {
        u32 a;
        float b;

        bool operator==(const Sample&) const = default;
    };

    // Compared by writing it, as it has a MaxBits and no Same.
    struct Reading
    {
        float level = 0.0f;
        u8 channel = 0;

        static constexpr u32 MaxBits = 10 + 3;

        static void Serialize(auto& archive, auto& reading)
        {
            archive.Serialize(reading.level, Encoding::Quantize{ 0.0f, 1.0f, 0.001f });
            archive.Serialize(reading.channel, Encoding::Bits{ 3 });
        }
    };

    template<typename T, typename E>
    std::vector<u8> Encode(const T& value, const E& encoding)
    {
        std::vector<u8> bytes;
        ArchiveWriter writer(bytes);
        writer.Serialize(value, encoding);
        writer.Finish();
        assert(!writer.IsError());
        return bytes;
    }

    template<typename T, typename E>
    T Decode(std::span<const u8> bytes, const E& encoding)
    {
        ArchiveReader reader(bytes);
        T value{};
        reader.Serialize(value, encoding);
        assert(!reader.IsError());
        return value;
    }

    // SerializesSame must say exactly whether the two values write the same bits.
    template<typename T, typename E>
    bool CheckSame(const T& a, const T& b, const E& encoding)
    {
        const bool same = SerializesSame(a, b, encoding);
        assert(same == (Encode(a, encoding) == Encode(b, encoding)));
        return same;
    }

    // Reads bits the writer was given directly, as a packet from someone else would hold them.
    template<typename T, typename E>
    bool ReadsAsError(u64 bits, u32 count, const E& encoding)
    {
        std::vector<u8> bytes;
        ArchiveWriter writer(bytes);
        writer.WriteBits64(bits, count);
        writer.Finish();

        ArchiveReader reader(bytes);
        T value{};
        reader.Serialize(value, encoding);
        return reader.IsError() && value == T{};
    }

    float RandomIn(std::mt19937& random, float min, float max)
    {
        return std::uniform_real_distribution<float>(min, max)(random);
    }

    Quaternion RandomRotation(std::mt19937& random)
    {
        std::normal_distribution<float> normal;
        return Quaternion(normal(random), normal(random), normal(random), normal(random)).Normalize();
    }

    // The angle between two rotations, which ignores the sign of either. atan2 keeps it precise
    // for small angles, where acos of the dot product does not.
    double AngleBetween(const Quaternion& a, const Quaternion& b)
    {
        double dot = 0.0;
        for (u32 index = 0; index < 4; ++index)
        {
            dot += static_cast<double>(a.Data[index]) * b.Data[index];
        }

        const double sign = dot < 0.0 ? -1.0 : 1.0;
        double difference = 0.0;
        double sum = 0.0;

        for (u32 index = 0; index < 4; ++index)
        {
            const double minus = a.Data[index] - sign * b.Data[index];
            const double plus = a.Data[index] + sign * b.Data[index];
            difference += minus * minus;
            sum += plus * plus;
        }

        return 4.0 * std::atan2(std::sqrt(difference), std::sqrt(sum));
    }
}

static void TestBitsEncoding()
{
    static_assert(GetMaxBits<u8>(Encoding::Bits{ 3 }) == 3);
    static_assert(GetMaxBits<Gear>(Encoding::Bits{ 3 }) == 3);

    std::mt19937 random(31);

    for (u32 iteration = 0; iteration < 1000000; ++iteration)
    {
        const u32 bits = random() % 64 + 1;
        const u64 value = (static_cast<u64>(random()) << 32 | random()) & ArchiveLowBits(bits);

        const std::vector<u8> bytes = Encode(value, Encoding::Bits{ bits });
        assert(bytes.size() == (bits + 7) / 8);
        assert(Decode<u64>(bytes, Encoding::Bits{ bits }) == value);
    }

    for (Gear gear : { Gear::Reverse, Gear::Neutral, Gear::Third })
    {
        assert(Decode<Gear>(Encode(gear, Encoding::Bits{ 3 }), Encoding::Bits{ 3 }) == gear);
    }

    // Wider than the type is malformed.
    assert(ReadsAsError<u8>(1, 9, Encoding::Bits{ 9 }));

    assert(CheckSame(u16{ 5 }, u16{ 5 }, Encoding::Bits{ 4 }));
    assert(!CheckSame(u16{ 5 }, u16{ 6 }, Encoding::Bits{ 4 }));
}

static void TestRange()
{
    static_assert(GetMaxBits<u8>(Encoding::Range{ 0, 7 }) == 3);
    static_assert(GetMaxBits<i32>(Encoding::Range{ -5, 5 }) == 4);
    static_assert(GetMaxBits<u32>(Encoding::Range{ 9, 9 }) == 0);
    static_assert(GetMaxBits<i64>(Encoding::Range{ std::numeric_limits<i64>::min(), std::numeric_limits<i64>::max() }) == 64);

    // Both ends.
    {
        const Encoding::Range range{ -5, 5 };
        assert(Decode<i32>(Encode(-5, range), range) == -5);
        assert(Decode<i32>(Encode(5, range), range) == 5);

        const Encoding::Range full{ std::numeric_limits<i64>::min(), std::numeric_limits<i64>::max() };
        assert(Decode<i64>(Encode(std::numeric_limits<i64>::min(), full), full) == std::numeric_limits<i64>::min());
        assert(Decode<i64>(Encode(std::numeric_limits<i64>::max(), full), full) == std::numeric_limits<i64>::max());

        const Encoding::Range bytes{ -128, 127 };
        assert(Decode<i8>(Encode(i8{ -128 }, bytes), bytes) == -128);
        assert(Encode(i8{ 127 }, bytes).size() == 1);
    }

    // One value writes nothing.
    {
        const Encoding::Range single{ 9, 9 };
        assert(Encode(9u, single).empty());

        ArchiveReader reader(std::span<const u8>{});
        u32 value = 0;
        reader.Serialize(value, single);
        assert(!reader.IsError() && value == 9);
    }

    // Enums, by their underlying values.
    {
        const Encoding::Range gears{ 0, 4 };
        assert(Decode<Gear>(Encode(Gear::Third, gears), gears) == Gear::Third);

        const Encoding::Range offsets{ -300, 300 };
        assert(GetMaxBits<Offset>(offsets) == 10);
        assert(Decode<Offset>(Encode(Offset::Low, offsets), offsets) == Offset::Low);
        assert(Decode<Offset>(Encode(Offset::High, offsets), offsets) == Offset::High);
    }

    std::mt19937 random(37);

    for (u32 iteration = 0; iteration < 1000000; ++iteration)
    {
        const i64 min = static_cast<i32>(random());
        const i64 max = min + random() % 100000;
        const i64 value = min + static_cast<i64>(random() % (max - min + 1));
        const Encoding::Range range{ min, max };

        const std::vector<u8> bytes = Encode(value, range);
        assert(bytes.size() == (GetMaxBits<i64>(range) + 7) / 8);
        assert(Decode<i64>(bytes, range) == value);
    }

    // A distance past max, or a value the type cannot hold, is malformed.
    assert(ReadsAsError<u32>(6, 3, Encoding::Range{ 0, 5 }));
    assert(ReadsAsError<i32>(7, 3, Encoding::Range{ -2, 3 }));
    assert(!ReadsAsError<u32>(5, 3, Encoding::Range{ 0, 5 }));
    assert(ReadsAsError<u8>(300, 10, Encoding::Range{ 0, 1000 }));
    assert(ReadsAsError<Gear>(5, 3, Encoding::Range{ 0, 5 }) == false);
    assert(ReadsAsError<Gear>(1, 9, Encoding::Range{ 0, 256 }) == false);
    assert(ReadsAsError<Gear>(256, 9, Encoding::Range{ 0, 256 }));

    assert(CheckSame(3, 3, Encoding::Range{ 0, 7 }));
    assert(!CheckSame(3, 4, Encoding::Range{ 0, 7 }));
}

static void TestQuantize()
{
    // The steps and widths are pinned, so a compiler that computes them differently fails here.
    static_assert(ArchiveQuantizeSteps({ -2048.0f, 2048.0f, 0.001f }) == 4096000);
    static_assert(ArchiveQuantizeSteps({ -128.0f, 128.0f, 0.01f }) == 25601);
    static_assert(ArchiveQuantizeSteps({ -32.0f, 32.0f, 0.01f }) == 6401);
    static_assert(ArchiveQuantizeSteps({ 0.0f, 1.0f, 1.0f / 255.0f }) == 255);
    static_assert(ArchiveQuantizeSteps({ -1.0f, 1.0f, 1.0f / 127.0f }) == 255);
    static_assert(ArchiveQuantizeSteps({ 0.0f, 1.0f, 0.5f }) == 2);
    static_assert(ArchiveQuantizeSteps({ 1.0f, 1.0f, 0.5f }) == 0);
    static_assert(ArchiveQuantizeSteps({ 0.0f, 1.0f, 0.0f }) == 0);
    static_assert(ArchiveQuantizeSteps({ 0.0f, 1.0f, 1e-10f }) == 0);

    static_assert(GetMaxBits<float>(Encoding::Quantize{ -2048.0f, 2048.0f, 0.001f }) == 22);
    static_assert(GetMaxBits<Vector3>(Encoding::Quantize{ -2048.0f, 2048.0f, 0.001f }) == 66);
    static_assert(GetMaxBits<Vector3>(Encoding::Quantize{ -128.0f, 128.0f, 0.01f }) == 45);
    static_assert(GetMaxBits<Vector3>(Encoding::Quantize{ -32.0f, 32.0f, 0.01f }) == 39);

    const Encoding::Quantize encodings[] = {
        { -2048.0f, 2048.0f, 0.001f },
        { -128.0f, 128.0f, 0.01f },
        { -32.0f, 32.0f, 0.01f },
        { 0.0f, 1.0f, 1.0f / 255.0f },
        { -1.0f, 1.0f, 1.0f / 127.0f },
        { 0.0f, 100.0f, 0.01f },
        { 0.0f, 1.0f, 0.5f },
    };

    std::mt19937 random(41);

    for (const Encoding::Quantize& quantize : encodings)
    {
        const u32 bits = GetMaxBits<float>(quantize);
        const double magnitude = Math::Max(std::abs(quantize.min), std::abs(quantize.max));
        const double bound = quantize.precision / 2.0 + magnitude * std::numeric_limits<float>::epsilon();

        // min and max read back exactly.
        assert(Decode<float>(Encode(quantize.min, quantize), quantize) == quantize.min);
        assert(Decode<float>(Encode(quantize.max, quantize), quantize) == quantize.max);

        double worst = 0.0;

        for (u32 iteration = 0; iteration < 1000000; ++iteration)
        {
            const float value = RandomIn(random, quantize.min, quantize.max);

            std::array<u8, 8> buffer = {};
            ArchiveWriter writer{ std::span<u8>(buffer) };
            writer.Serialize(value, quantize);
            assert(writer.GetBitsWritten() == bits);

            ArchiveReader reader(writer.Finish());
            float read = 0.0f;
            reader.Serialize(read, quantize);
            assert(!reader.IsError());

            const double error = std::abs(static_cast<double>(read) - value);
            assert(error <= bound);
            worst = Math::Max(worst, error);
        }

        std::printf("Quantize [%g, %g] by %g: %u bits, worst error %g\n", quantize.min, quantize.max, quantize.precision, bits, worst);

        // An index past the last step is malformed.
        const u64 steps = ArchiveQuantizeSteps(quantize);
        if (steps + 1 <= ArchiveLowBits(bits))
        {
            assert(ReadsAsError<float>(steps + 1, bits, quantize));
        }
        assert(!ReadsAsError<float>(steps, bits, quantize));
    }

    // Vectors take it for each component.
    {
        const Encoding::Quantize position{ -2048.0f, 2048.0f, 0.001f };
        const Vector3 value(12.3456f, -2047.9991f, 0.0004f);
        const std::vector<u8> bytes = Encode(value, position);
        assert(bytes.size() == 9);

        const Vector3 read = Decode<Vector3>(bytes, position);
        for (u32 axis = 0; axis < 3; ++axis)
        {
            assert(std::abs(read.data[axis] - value.data[axis]) <= 0.0005f + 2048.0f * std::numeric_limits<float>::epsilon());
        }

        const std::array<float, 4> axes = { 0.0f, 0.25f, 0.5f, 1.0f };
        const Encoding::Quantize quarters{ 0.0f, 1.0f, 0.25f };
        const std::array<float, 4> read_axes = Decode<std::array<float, 4>>(Encode(axes, quarters), quarters);
        assert(read_axes == axes);
    }

    // Changes smaller than a step are the same on the wire, and Same says so.
    {
        const Encoding::Quantize speed{ -128.0f, 128.0f, 0.01f };
        u32 same = 0;

        for (u32 iteration = 0; iteration < 100000; ++iteration)
        {
            const float a = RandomIn(random, -127.0f, 127.0f);
            const float b = a + RandomIn(random, -0.02f, 0.02f);
            same += CheckSame(a, b, speed) ? 1 : 0;
        }

        assert(same > 10000 && same < 90000);
        // From values on a step, so a small change cannot cross to the next one.
        const Vector3 on_step = Decode<Vector3>(Encode(Vector3(1.0f, 2.0f, 3.0f), speed), speed);
        assert(CheckSame(on_step, on_step + Vector3(0.002f, -0.002f, 0.002f), speed));
        assert(!CheckSame(on_step, on_step + Vector3(0.0f, 0.0f, 0.02f), speed));
    }
}

static void TestUnitQuat()
{
    static_assert(GetMaxBits<Quaternion>(Encoding::UnitQuat{}) == 32);
    static_assert(GetMaxBits<Quaternion>(Encoding::UnitQuat{ 12 }) == 38);

    std::mt19937 random(43);

    for (u32 bits : { 8u, 10u, 12u, 16u })
    {
        const Encoding::UnitQuat encoding{ bits };
        const double step = 2.0 * 0.70710678118654752440 / static_cast<double>((1u << bits) - 1);

        // Each component within half a step, and the restored one within three halves.
        const double bound = 3.5 * step;

        std::vector<Quaternion> rotations;

        for (u32 index = 0; index < 1000000; ++index)
        {
            rotations.push_back(RandomRotation(random));
        }

        for (u32 index = 0; index < 1000; ++index)
        {
            const Vector3 axis = Vector3(RandomIn(random, -1.0f, 1.0f), RandomIn(random, -1.0f, 1.0f), RandomIn(random, -1.0f, 1.0f)).Normalize();
            rotations.push_back(Quaternion::FromAxisAngle(axis, RandomIn(random, -0.001f, 0.001f)));
            rotations.push_back(Quaternion::FromAxisAngle(Vector3(1.0f, 0.0f, 0.0f), 3.14159265f + RandomIn(random, -0.001f, 0.001f)));
        }

        rotations.push_back(Quaternion());
        rotations.push_back(Quaternion(0.0f, 1.0f, 0.0f, 0.0f));
        rotations.push_back(Quaternion(0.0f, 0.0f, 0.0f, -1.0f));
        rotations.push_back(Quaternion(0.5f, -0.5f, 0.5f, -0.5f));
        rotations.push_back(Quaternion(0.70710678f, 0.70710678f, 0.0f, 0.0f));

        double worst = 0.0;

        for (const Quaternion& rotation : rotations)
        {
            std::array<u8, 8> buffer = {};
            ArchiveWriter writer{ std::span<u8>(buffer) };
            writer.Serialize(rotation, encoding);
            assert(writer.GetBitsWritten() == 2 + 3 * bits);

            ArchiveReader reader(writer.Finish());
            Quaternion read;
            reader.Serialize(read, encoding);
            assert(!reader.IsError());
            assert(std::abs(read.Magnitude() - 1.0f) < 1e-5f);

            const double angle = AngleBetween(rotation, read);
            if (angle > bound)
            {
                std::printf("%u bits: (%g, %g, %g, %g) read as (%g, %g, %g, %g), %g > %g\n", bits, rotation.w, rotation.wi, rotation.wj, rotation.wk, read.w, read.wi, read.wj, read.wk, angle, bound);
            }
            assert(angle <= bound);
            worst = Math::Max(worst, angle);
        }

        std::printf("UnitQuat %u bits: worst error %g degrees\n", bits, worst * 180.0 / 3.14159265358979);
    }

    // q and -q are one rotation, and write the same bits.
    for (u32 index = 0; index < 10000; ++index)
    {
        const Quaternion q = RandomRotation(random);
        const Quaternion negated(-q.w, -q.wi, -q.wj, -q.wk);
        assert(Encode(q, Encoding::UnitQuat{}) == Encode(negated, Encoding::UnitQuat{}));
        assert(CheckSame(q, negated, Encoding::UnitQuat{}));
    }

    // Small turns below the precision are the same; larger ones are not.
    {
        const Quaternion q = RandomRotation(random);
        const Quaternion turned = (q * Quaternion::FromAxisAngle(Vector3(0.0f, 1.0f, 0.0f), 0.1f)).Normalize();
        assert(!CheckSame(q, turned, Encoding::UnitQuat{}));
        assert(CheckSame(q, q, Encoding::UnitQuat{}));

        u32 same = 0;
        for (u32 iteration = 0; iteration < 10000; ++iteration)
        {
            const Quaternion a = RandomRotation(random);
            const Quaternion b = (a * Quaternion::FromAxisAngle(Vector3(1.0f, 0.0f, 0.0f), RandomIn(random, -0.002f, 0.002f))).Normalize();
            same += CheckSame(a, b, Encoding::UnitQuat{}) ? 1 : 0;
        }
        assert(same > 100 && same < 9900);
    }

    // Three components whose squares add up to more than one are malformed.
    {
        const u64 largest = 0;
        const u64 most = 1023;
        const u64 bits = largest | most << 2 | most << 12 | most << 22;

        std::vector<u8> bytes;
        ArchiveWriter writer(bytes);
        writer.WriteBits64(bits, 32);
        writer.Finish();

        ArchiveReader reader(bytes);
        Quaternion read(0.0f, 1.0f, 0.0f, 0.0f);
        reader.Serialize(read, Encoding::UnitQuat{});
        assert(reader.IsError());
        assert(read.w == 1.0f && read.wi == 0.0f && read.wj == 0.0f && read.wk == 0.0f);
    }
}

static void TestSame()
{
    assert(CheckSame(1.5f, 1.5f, Encoding::Default{}));
    assert(!CheckSame(0.0f, -0.0f, Encoding::Default{}));
    assert(CheckSame(Quaternion(), Quaternion(), Encoding::Default{}));
    assert(CheckSame(7u, 7u, Encoding::VarUInt{}));
    assert(!CheckSame(7u, 8u, Encoding::VarUInt{}));
    assert(CheckSame(std::string("abc"), std::string("abc"), Encoding::Default{}));
    assert(!CheckSame(std::string("abc"), std::string("abd"), Encoding::Default{}));
    assert(!CheckSame(std::vector<u16>{ 1, 2 }, std::vector<u16>{ 1, 2, 3 }, Encoding::Default{}));
    assert(CheckSame(std::vector<float>{ 0.1f, 0.2f }, std::vector<float>{ 0.1001f, 0.2f }, Encoding::Quantize{ 0.0f, 1.0f, 0.01f }));

    assert(CheckSame(Sample{ 1, 2.0f }, Sample{ 1, 2.0f }, Encoding::Raw{}));
    assert(!CheckSame(Sample{ 1, 2.0f }, Sample{ 1, 2.5f }, Encoding::Raw{}));

    static_assert(GetMaxBits<float>(Encoding::Quantize{ 0.0f, 1.0f, 0.001f }) == 10);

    assert(CheckSame(Reading{ 0.5f, 2 }, Reading{ 0.50001f, 2 }, Encoding::Default{}));
    assert(!CheckSame(Reading{ 0.5f, 2 }, Reading{ 0.5f, 3 }, Encoding::Default{}));
    assert(!CheckSame(Reading{ 0.5f, 2 }, Reading{ 0.6f, 2 }, Encoding::Default{}));
}

namespace
{
    // Memory whose last byte is followed by a page that cannot be read, so a read past the end
    // of a buffer placed against it crashes the test instead of going unseen.
    class FencedMemory
    {
    public:
        FencedMemory()
        {
#if RK_PLATFORM_WINDOWS
            SYSTEM_INFO info;
            GetSystemInfo(&info);
            page = info.dwPageSize;
            base = static_cast<u8*>(VirtualAlloc(nullptr, page * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
            DWORD previous = 0;
            assert(base != nullptr && VirtualProtect(base + page, page, PAGE_NOACCESS, &previous));
#elif RK_PLATFORM_LINUX
            page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
            base = static_cast<u8*>(mmap(nullptr, page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
            assert(base != MAP_FAILED && mprotect(base + page, page, PROT_NONE) == 0);
#endif
        }

        ~FencedMemory()
        {
#if RK_PLATFORM_WINDOWS
            VirtualFree(base, 0, MEM_RELEASE);
#elif RK_PLATFORM_LINUX
            munmap(base, page * 2);
#endif
        }

        FencedMemory(const FencedMemory&) = delete;
        FencedMemory& operator=(const FencedMemory&) = delete;

        // The last bytes of the readable page.
        std::span<u8> Get(size_t size)
        {
            assert(size <= page);
            return { base + page - size, size };
        }

    private:
        u8* base = nullptr;
        size_t page = 0;
    };

    // Bytes that are random, or runs of zeros and ones, which reach further into the decoders.
    void FillFuzz(std::span<u8> bytes, std::mt19937& random)
    {
        const u32 style = random() % 4;

        for (u8& byte : bytes)
        {
            switch (style)
            {
            case 0: byte = static_cast<u8>(random()); break;
            case 1: byte = random() % 4 == 0 ? static_cast<u8>(random()) : 0; break;
            case 2: byte = random() % 4 == 0 ? static_cast<u8>(random()) : 0xFF; break;
            default: byte = static_cast<u8>(random() % 3 == 0 ? random() : random() % 4); break;
            }
        }
    }

    template<typename T, typename E = Encoding::Default>
    T FuzzRead(ArchiveReader& reader, T value, const E& encoding = {})
    {
        reader.Serialize(value, encoding);
        return value;
    }

    bool IsZero(const Vector3& vector)
    {
        return vector.x == 0.0f && vector.y == 0.0f && vector.z == 0.0f;
    }

    bool IsUnit(const Quaternion& quaternion)
    {
        return std::isfinite(quaternion.Magnitude()) && std::abs(quaternion.Magnitude() - 1.0f) < 1e-5f;
    }

    // One read of the fuzzer. When the reader was in error before it, whatever it reads is zero,
    // empty, or for a rotation the identity.
    void FuzzOneRead(ArchiveReader& reader, std::mt19937& random)
    {
        const bool was_error = reader.IsError();

        switch (random() % 26)
        {
        case 0:
        {
            const u32 value = reader.ReadBits(random() % 32 + 1);
            assert(!was_error || value == 0);
            break;
        }
        case 1:
        {
            const u64 value = reader.ReadBits64(random() % 64 + 1);
            assert(!was_error || value == 0);
            break;
        }
        case 2:
        {
            const bool value = reader.ReadBool();
            assert(!was_error || !value);
            break;
        }
        case 3:
        {
            std::array<u8, 16> bytes;
            bytes.fill(0x5A);
            const size_t count = random() % 17;
            reader.ReadBytes({ bytes.data(), count });
            assert(!reader.IsError() || std::all_of(bytes.begin(), bytes.begin() + count, [](u8 byte) { return byte == 0; }));
            assert(std::all_of(bytes.begin() + count, bytes.end(), [](u8 byte) { return byte == 0x5A; }));
            break;
        }
        case 4:
            reader.Align();
            break;
        case 5:
            assert(FuzzRead<u8>(reader, 7) == 0 || !was_error);
            break;
        case 6:
            assert(FuzzRead<i32>(reader, 7) == 0 || !was_error);
            break;
        case 7:
            assert(FuzzRead<u64>(reader, 7) == 0 || !was_error);
            break;
        case 8:
        {
            const float value = FuzzRead<float>(reader, 7.0f);
            assert(std::isfinite(value) && (!was_error || value == 0.0f));
            break;
        }
        case 9:
        {
            const double value = FuzzRead<double>(reader, 7.0);
            assert(std::isfinite(value) && (!was_error || value == 0.0));
            break;
        }
        case 10:
            assert(FuzzRead<u32>(reader, 7, Encoding::VarUInt{}) == 0 || !was_error);
            break;
        case 11:
            assert(FuzzRead<u64>(reader, 7, Encoding::VarUInt{}) == 0 || !was_error);
            break;
        case 12:
        {
            const u32 bits = random() % 16 + 1;
            const u16 value = FuzzRead<u16>(reader, 7, Encoding::Bits{ bits });
            assert(value <= ArchiveLowBits(bits) && (!was_error || value == 0));
            break;
        }
        case 13:
        {
            const i32 value = FuzzRead<i32>(reader, 7, Encoding::Range{ -1000, 1000 });
            assert(value >= -1000 && value <= 1000 && (!was_error || value == 0));
            break;
        }
        case 14:
        {
            const Gear value = FuzzRead<Gear>(reader, Gear::Second, Encoding::Range{ 0, 4 });
            assert(static_cast<u8>(value) <= 4 && (!was_error || value == Gear::Reverse));
            break;
        }
        case 15:
        {
            const float value = FuzzRead<float>(reader, 7.0f, Encoding::Quantize{ -2048.0f, 2048.0f, 0.001f });
            assert(value >= -2048.0f && value <= 2048.0f && (!was_error || value == 0.0f));
            break;
        }
        case 16:
        {
            const Vector3 value = FuzzRead<Vector3>(reader, Vector3(7.0f, 7.0f, 7.0f), Encoding::Quantize{ -128.0f, 128.0f, 0.01f });
            assert(std::abs(value.x) <= 128.0f && std::abs(value.y) <= 128.0f && std::abs(value.z) <= 128.0f);
            assert(!was_error || IsZero(value));
            break;
        }
        case 17:
        {
            const Quaternion value = FuzzRead<Quaternion>(reader, Quaternion(0.0f, 0.0f, 0.0f, 0.0f), Encoding::UnitQuat{ static_cast<u32>(random() % 15 + 2) });
            assert(IsUnit(value));
            assert(!was_error || (value.w == 1.0f && value.wi == 0.0f && value.wj == 0.0f && value.wk == 0.0f));
            break;
        }
        case 18:
        {
            const Quaternion value = FuzzRead<Quaternion>(reader, Quaternion());
            assert(std::isfinite(value.w) && std::isfinite(value.wi) && std::isfinite(value.wj) && std::isfinite(value.wk));
            assert(!was_error || (value.w == 0.0f && value.wi == 0.0f && value.wj == 0.0f && value.wk == 0.0f));
            break;
        }
        case 19:
        {
            std::string text = "junk";
            reader >> Bounded(text, 64);
            assert(text.size() <= 64 && (!was_error || text.empty()));
            break;
        }
        case 20:
        {
            const size_t remaining = reader.GetBitsRemaining() / 8;
            const std::string text = FuzzRead<std::string>(reader, "junk");
            assert(text.size() <= remaining && (!was_error || text.empty()));
            break;
        }
        case 21:
        {
            std::vector<u16> values = { 7 };
            reader >> Bounded(values, 32);
            assert(values.size() <= 32 && (!was_error || values.empty()));
            break;
        }
        case 22:
        {
            const u64 remaining = reader.GetBitsRemaining();
            const std::vector<u32> values = FuzzRead<std::vector<u32>>(reader, { 7 }, Encoding::VarUInt{});
            assert(values.size() <= remaining && (!was_error || values.empty()));
            break;
        }
        case 23:
        {
            const Reading value = FuzzRead<Reading>(reader, Reading{ 0.5f, 3 });
            assert(value.level >= 0.0f && value.level <= 1.0f && value.channel < 8);
            assert(!was_error || (value.level == 0.0f && value.channel == 0));
            break;
        }
        case 24:
        {
            const Sample value = FuzzRead<Sample>(reader, Sample{ 7, 7.0f }, Encoding::Raw{});
            assert(!was_error || (value.a == 0 && std::bit_cast<u32>(value.b) == 0));
            break;
        }
        default:
            assert(!FuzzRead<bool>(reader, true) || !was_error);
            break;
        }
    }
}

// Random buffers against the end of readable memory, each read with a random sequence of reads
// and encodings, past the point the reader fails.
static void TestReaderFuzz()
{
    FencedMemory memory;
    std::mt19937 random(61);

    u32 failed = 0;

    for (u32 iteration = 0; iteration < 100000; ++iteration)
    {
        const std::span<u8> bytes = memory.Get(random() % 1501);
        FillFuzz(bytes, random);

        ArchiveReader reader(bytes);
        const u32 reads = random() % 64 + 1;

        for (u32 read = 0; read < reads; ++read)
        {
            FuzzOneRead(reader, random);
            assert(reader.GetBitsRead() <= bytes.size() * 8);
        }

        failed += reader.IsError() ? 1 : 0;
    }

    // Most buffers have to fail somewhere, or the fuzzer reaches nothing.
    assert(failed > 50000 && failed < 100000);
    std::printf("Reader fuzz: %u of 100000 buffers failed\n", failed);
}

namespace
{
    // A write the writer fuzz makes, and what reading it gives back.
    struct FuzzWrite
    {
        u32 kind = 0;
        u64 value = 0;
        u32 bits = 0;
        float number = 0.0f;
        Quaternion rotation;
        std::vector<u8> bytes;
        std::string text;
        std::vector<u16> values;
    };

    constexpr Encoding::Quantize FuzzPosition{ -2048.0f, 2048.0f, 0.001f };

    FuzzWrite MakeFuzzWrite(std::mt19937& random)
    {
        FuzzWrite write;
        write.kind = random() % 12;

        const u64 wide = static_cast<u64>(random()) << 32 | random();

        switch (write.kind)
        {
        case 0:
            write.bits = random() % 32 + 1;
            write.value = wide & ArchiveLowBits(write.bits);
            break;
        case 1:
            write.bits = random() % 64 + 1;
            write.value = wide & ArchiveLowBits(write.bits);
            break;
        case 2:
            write.value = random() % 2;
            break;
        case 3:
            write.bytes.resize(random() % 25);
            FillFuzz(write.bytes, random);
            break;
        case 5:
            write.value = wide >> (random() % 64);
            break;
        case 6:
            write.value = static_cast<u64>(static_cast<i64>(random() % 2001) - 1000);
            break;
        case 7:
            write.number = Decode<float>(Encode(std::uniform_real_distribution<float>(-2048.0f, 2048.0f)(random), FuzzPosition), FuzzPosition);
            break;
        case 8:
            write.rotation = RandomRotation(random);
            break;
        case 9:
            write.text.resize(random() % 41);
            for (char& character : write.text)
            {
                character = static_cast<char>('a' + random() % 26);
            }
            break;
        case 10:
            write.values.resize(random() % 33);
            for (u16& value : write.values)
            {
                value = static_cast<u16>(random());
            }
            break;
        case 11:
            write.number = std::uniform_real_distribution<float>(-1e6f, 1e6f)(random);
            break;
        default:
            break;
        }

        return write;
    }

    void WriteFuzz(ArchiveWriter& writer, const FuzzWrite& write)
    {
        switch (write.kind)
        {
        case 0: writer.WriteBits(static_cast<u32>(write.value), write.bits); break;
        case 1: writer.WriteBits64(write.value, write.bits); break;
        case 2: writer.WriteBool(write.value != 0); break;
        case 3: writer.WriteBytes(write.bytes); break;
        case 4: writer.Align(); break;
        case 5: writer.Serialize(write.value, Encoding::VarUInt{}); break;
        case 6: writer.Serialize(static_cast<i32>(static_cast<i64>(write.value)), Encoding::Range{ -1000, 1000 }); break;
        case 7: writer.Serialize(write.number, FuzzPosition); break;
        case 8: writer.Serialize(write.rotation, Encoding::UnitQuat{}); break;
        case 9: writer << Bounded(write.text, 64); break;
        case 10: writer << Bounded(write.values, 32); break;
        default: writer.Serialize(write.number); break;
        }
    }

    void CheckFuzz(ArchiveReader& reader, const FuzzWrite& write)
    {
        switch (write.kind)
        {
        case 0: assert(reader.ReadBits(write.bits) == write.value); break;
        case 1: assert(reader.ReadBits64(write.bits) == write.value); break;
        case 2: assert(reader.ReadBool() == (write.value != 0)); break;
        case 3:
        {
            std::vector<u8> bytes(write.bytes.size());
            reader.ReadBytes(bytes);
            assert(bytes == write.bytes);
            break;
        }
        case 4: reader.Align(); break;
        case 5: assert(FuzzRead<u64>(reader, 0, Encoding::VarUInt{}) == write.value); break;
        case 6: assert(FuzzRead<i32>(reader, 0, Encoding::Range{ -1000, 1000 }) == static_cast<i32>(static_cast<i64>(write.value))); break;
        case 7: assert(FuzzRead<float>(reader, 0.0f, FuzzPosition) == write.number); break;
        case 8:
        {
            const Quaternion read = FuzzRead<Quaternion>(reader, Quaternion(), Encoding::UnitQuat{});
            const Quaternion expected = Decode<Quaternion>(Encode(write.rotation, Encoding::UnitQuat{}), Encoding::UnitQuat{});
            assert(read.w == expected.w && read.wi == expected.wi && read.wj == expected.wj && read.wk == expected.wk);
            break;
        }
        case 9:
        {
            std::string text;
            reader >> Bounded(text, 64);
            assert(text == write.text);
            break;
        }
        case 10:
        {
            std::vector<u16> values;
            reader >> Bounded(values, 32);
            assert(values == write.values);
            break;
        }
        default: assert(FuzzRead<float>(reader, 0.0f) == write.number); break;
        }

        assert(!reader.IsError());
    }
}

// Random writes into buffers too small for all of them. A write that fails is taken back to the
// mark before it, as a packet writer does, and some that fit are taken back too. What is kept
// reads back exactly, and nothing is written outside the buffer.
static void TestWriterFuzz()
{
    std::mt19937 random(67);

    for (u32 iteration = 0; iteration < 20000; ++iteration)
    {
        const bool growing = random() % 2 == 0;

        GuardedBuffer buffer(random() % 300, 0xEE);
        std::vector<u8> storage(random() % 8, 0xAB);
        const std::vector<u8> prefix = storage;

        std::vector<FuzzWrite> kept;
        std::span<const u8> written;

        {
            std::unique_ptr<ArchiveWriter> writer = growing ? std::make_unique<ArchiveWriter>(storage) : std::make_unique<ArchiveWriter>(buffer.Span());
            const u32 writes = random() % 64 + 1;

            for (u32 index = 0; index < writes; ++index)
            {
                const FuzzWrite write = MakeFuzzWrite(random);
                const ArchiveWriter::Mark mark = writer->GetMark();

                WriteFuzz(*writer, write);

                if (writer->IsError() || random() % 16 == 0)
                {
                    writer->Rewind(mark);
                    assert(!writer->IsError() && writer->GetBitsWritten() == mark.bits);
                }
                else
                {
                    kept.push_back(write);
                }

                assert(buffer.AreGuardsIntact());
            }

            written = writer->Finish();
            assert(buffer.AreGuardsIntact());

            if (growing)
            {
                assert(std::equal(prefix.begin(), prefix.end(), storage.begin()));
                written = std::span<const u8>(storage).subspan(prefix.size());
            }
            else
            {
                std::vector<u8> copy(written.begin(), written.end());
                written = {};
                storage = std::move(copy);
                written = storage;
            }
        }

        ArchiveReader reader(written);

        for (const FuzzWrite& write : kept)
        {
            CheckFuzz(reader, write);
        }

        assert(reader.GetBitsRemaining() < 8);
    }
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
    TestBitsEncoding();
    TestRange();
    TestQuantize();
    TestUnitQuat();
    TestSame();
    TestReaderFuzz();
    TestWriterFuzz();

    std::printf("All archive tests passed\n");
    return 0;
}
