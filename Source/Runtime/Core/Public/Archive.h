#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstring>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

#include <Assertion.h>
#include <CoreTypes.h>
#include <Math/Quaternion.h>
#include <Math/Vector.h>

// Bit-packed serialization, for files and the network alike. An ArchiveWriter writes, an
// ArchiveReader reads, and a type serializes with one function that takes either:
//
//     struct Pose
//     {
//         Vector3 position;
//         Quaternion rotation;
//         u32 lap = 0;
//
//         static void Serialize(auto& archive, auto& pose)
//         {
//             archive.Serialize(pose.position);
//             archive.Serialize(pose.rotation);
//             archive.Serialize(pose.lap, Encoding::VarUInt{});
//         }
//     };
//
// The writer passes a const value, the reader one it fills. A type that cannot hold the function
// specializes Serializer<T> beside it instead. A type with neither does not compile.
//
// Errors are sticky: a write that does not fit writes nothing, and a read past the end or of a
// malformed value returns zero, so a caller checks IsError() once, at the end.
static_assert(std::endian::native == std::endian::little, "Archives store words in the native order");

constexpr u64 ArchiveLowBits(u32 bits)
{
    return bits >= 64 ? ~0ull : (1ull << bits) - 1;
}

// The size of a value whose encoding sets no limit on it.
inline constexpr u32 ArchiveUnbounded = 0xFFFFFFFFu;

constexpr u32 ArchiveAddBits(u32 a, u32 b)
{
    return a > ArchiveUnbounded - b ? ArchiveUnbounded : a + b;
}

constexpr u32 ArchiveMultiplyBits(u32 bits, u64 count)
{
    return count != 0 && bits > ArchiveUnbounded / count ? ArchiveUnbounded : static_cast<u32>(bits * count);
}

// How a value is written. An encoding is a small literal type, so it can sit in constexpr
// metadata, and the encoders of each type say which encodings they take.
namespace Encoding
{
    // Each type's own encoding: the built-ins below, or the type's Serialize.
    struct Default {};

    // An unsigned integer as a count of its significant bits, then those bits: 6 bits for zero or
    // one, at most 37 for a u32 and 70 for a u64.
    struct VarUInt {};

    // The bytes of a trivially copyable value, from the next byte. For bulk data, such as a vector
    // of vertices, which it copies whole.
    struct Raw {};

    // The low bits of an unsigned integer or an enum, which has no bits set above them.
    struct Bits
    {
        u32 bits;
    };

    // An integer or an enum from min to max, both included, as its distance from min.
    struct Range
    {
        i64 min;
        i64 max;
    };

    // A float from min to max as the nearest of evenly spaced steps no wider than precision, so it
    // reads back within half a precision, and min and max exactly. A value outside the range is a
    // mistake, which is reported and clamped. Vectors and arrays take it for each component.
    struct Quantize
    {
        float min;
        float max;
        float precision;
    };

    // A rotation as the index of its largest component and the other three at `bits` each, which
    // is 32 bits at the default. q and -q are the same rotation and write the same bits.
    struct UnitQuat
    {
        u32 bits = 10;
    };
}

// How an encoding writes and reads one type, its worst-case size in bits, and whether two values
// write the same bits. A combination that is not specialized does not compile.
template<typename E, typename T>
struct Encoder;

template<typename T>
concept ArchiveWrapper = requires { T::IsArchiveWrapper; };

class Archive
{
public:
    bool IsError() const
    {
        return is_error;
    }

    // For a value its encoding cannot hold, or a read that is malformed.
    void SetError()
    {
        is_error = true;
    }

    // Sets the error when the condition fails, so a decoder validates as it reads.
    bool Check(bool condition)
    {
        if (!condition)
        {
            is_error = true;
        }

        return condition;
    }

protected:
    Archive() = default;

    u64 bit_count = 0;
    bool is_error = false;
};

class ArchiveWriter final : public Archive
{
public:
    static constexpr bool Loading = false;

    struct Mark
    {
        u64 bits;
    };

    // Writes into the buffer and never allocates. What does not fit sets the error.
    explicit ArchiveWriter(std::span<u8> buffer);

    // Appends to the vector, which grows as it needs. The vector holds what was written once
    // Finish is called, which the destructor also does.
    explicit ArchiveWriter(std::vector<u8>& buffer);

    ~ArchiveWriter();

    ArchiveWriter(const ArchiveWriter&) = delete;
    ArchiveWriter& operator=(const ArchiveWriter&) = delete;

    template<typename T, typename E = Encoding::Default>
    void Serialize(const T& value, const E& encoding = {})
    {
        Encoder<E, T>::Write(*this, value, encoding);
    }

    // Aligns to a byte first.
    void SerializeBytes(const void* bytes, u64 size)
    {
        WriteBytes({ static_cast<const u8*>(bytes), size });
    }

    // Between 1 and 32 bits, of a value with no bits set above them.
    void WriteBits(u32 value, u32 bits)
    {
        debug_ensure(bits >= 1 && bits <= 32);
        debug_ensure(bits >= 32 || value >> bits == 0);

        if (is_error || bits == 0 || bits > 32 || (bits > capacity_bits - bit_count && !Grow(bits)))
        {
            is_error = true;
            return;
        }

        const u32 offset = static_cast<u32>(bit_count % 32);
        scratch |= (value & ArchiveLowBits(bits)) << offset;
        bit_count += bits;

        if (offset + bits >= 32)
        {
            const u32 word = static_cast<u32>(scratch);
            std::memcpy(data + (bit_count / 32 - 1) * 4, &word, sizeof(word));
            scratch >>= 32;
        }
    }

    // Between 1 and 64 bits. Written whole or not at all.
    void WriteBits64(u64 value, u32 bits)
    {
        debug_ensure(bits >= 1 && bits <= 64);
        debug_ensure(bits >= 64 || value >> bits == 0);

        if (bits <= 32)
        {
            WriteBits(static_cast<u32>(value), bits);
            return;
        }

        if (is_error || bits > 64 || (bits > capacity_bits - bit_count && !Grow(bits)))
        {
            is_error = true;
            return;
        }

        WriteBits(static_cast<u32>(value), 32);
        WriteBits(static_cast<u32>(value >> 32), bits - 32);
    }

    void WriteBool(bool value)
    {
        WriteBits(value ? 1u : 0u, 1);
    }

    // Aligns to a byte first.
    void WriteBytes(std::span<const u8> bytes);

    // Pads with zero bits to the next byte.
    void Align()
    {
        const u32 padding = static_cast<u32>((8 - bit_count % 8) % 8);

        if (padding > 0)
        {
            WriteBits(0, padding);
        }
    }

    // Stores the bits still held back, and returns every byte written. Writing can go on after it.
    std::span<const u8> Finish();

    Mark GetMark() const
    {
        return { bit_count };
    }

    // Drops what was written after the mark, and the error a write past it set.
    void Rewind(Mark mark);

    u64 GetBitsWritten() const
    {
        return bit_count;
    }

    // Before a writer on a vector grows it.
    u64 GetBitsAvailable() const
    {
        return capacity_bits - bit_count;
    }

private:
    bool Grow(u64 bits);

    u8* data;
    u64 capacity_bits;

    // The bits of the word being written, which is stored once it is whole.
    u64 scratch = 0;

    std::vector<u8>* storage = nullptr;
    size_t start = 0;
};

class ArchiveReader final : public Archive
{
public:
    static constexpr bool Loading = true;

    explicit ArchiveReader(std::span<const u8> buffer);

    template<typename T, typename E = Encoding::Default>
    void Serialize(T&& value, const E& encoding = {})
    {
        using Type = std::remove_cvref_t<T>;

        static_assert(!std::is_const_v<std::remove_reference_t<T>>, "A reader needs a value it can write to");
        static_assert(std::is_lvalue_reference_v<T> || ArchiveWrapper<Type>, "A reader needs a value that outlives the read");

        Encoder<E, Type>::Read(*this, value, encoding);
    }

    // Aligns to a byte first. Zero-fills the bytes on failure.
    void SerializeBytes(void* bytes, u64 size)
    {
        ReadBytes({ static_cast<u8*>(bytes), size });
    }

    // Between 1 and 32 bits.
    u32 ReadBits(u32 bits)
    {
        debug_ensure(bits >= 1 && bits <= 32);

        if (is_error || bits == 0 || bits > 32 || bits > total_bits - bit_count)
        {
            is_error = true;
            return 0;
        }

        const u64 window = Load(bit_count / 8) >> (bit_count % 8);
        bit_count += bits;

        return static_cast<u32>(window & ArchiveLowBits(bits));
    }

    // Between 1 and 64 bits.
    u64 ReadBits64(u32 bits)
    {
        debug_ensure(bits >= 1 && bits <= 64);

        if (bits <= 32)
        {
            return ReadBits(bits);
        }

        if (is_error || bits > 64 || bits > total_bits - bit_count)
        {
            is_error = true;
            return 0;
        }

        const u64 low = ReadBits(32);
        const u64 high = ReadBits(bits - 32);

        return low | high << 32;
    }

    bool ReadBool()
    {
        return ReadBits(1) != 0;
    }

    // Aligns to a byte first. Zero-fills the bytes on failure.
    void ReadBytes(std::span<u8> bytes);

    // Skips to the next byte. Padding that is not zero is malformed.
    void Align()
    {
        const u32 padding = static_cast<u32>((8 - bit_count % 8) % 8);

        if (padding > 0)
        {
            Check(ReadBits(padding) == 0);
        }
    }

    u64 GetBitsRead() const
    {
        return bit_count;
    }

    u64 GetBitsRemaining() const
    {
        return total_bits - bit_count;
    }

private:
    // The eight bytes from the index, as one value, with zeros past the end of the buffer.
    u64 Load(u64 byte) const
    {
        u64 window = 0;
        const u64 available = size - byte;

        std::memcpy(&window, data + byte, available < sizeof(window) ? available : sizeof(window));

        return window;
    }

    const u8* data;
    u64 size;
    u64 total_bits;
};

// For a Serialize that takes `auto& archive`: if constexpr (IsLoading<decltype(archive)>)
template<typename A>
inline constexpr bool IsLoading = std::remove_cvref_t<A>::Loading;

template<typename T>
ArchiveWriter& operator<<(ArchiveWriter& writer, const T& value)
{
    writer.Serialize(value);
    return writer;
}

template<typename T>
ArchiveReader& operator>>(ArchiveReader& reader, T&& value)
{
    reader.Serialize(std::forward<T>(value));
    return reader;
}

// Specialized beside a type that cannot have a Serialize of its own, with the same function:
//
//     template<>
//     struct Serializer<AABB>
//     {
//         static constexpr u32 MaxBits = 192;
//
//         static void Serialize(auto& archive, auto& aabb)
//         {
//             archive.Serialize(aabb.min);
//             archive.Serialize(aabb.max);
//         }
//     };
//
// MaxBits is optional, here or as a static member beside a type's own Serialize. Without it, the
// size of the type is ArchiveUnbounded.
template<typename T>
struct Serializer {};

template<typename T>
concept HasSerializer = requires(ArchiveWriter& writer, ArchiveReader& reader, const T& constant, T& value)
{
    Serializer<T>::Serialize(writer, constant);
    Serializer<T>::Serialize(reader, value);
};

template<typename T>
concept HasSerializeFunction = requires(ArchiveWriter& writer, ArchiveReader& reader, const T& constant, T& value)
{
    T::Serialize(writer, constant);
    T::Serialize(reader, value);
};

template<typename T>
concept Serializable = HasSerializer<T> || HasSerializeFunction<T>;

template<typename E, typename T>
struct Encoder
{
    static_assert(sizeof(T) == 0, "No encoding of this type: give it a static Serialize(auto& archive, auto& value), specialize Serializer<T> beside it, or use an encoding that supports it");
};

template<typename T, typename E = Encoding::Default>
constexpr u32 GetMaxBits(const E& encoding = {})
{
    return Encoder<E, T>::MaxBits(encoding);
}

// Whether the two values write the same bits, which is how a change too small for the encoding
// to carry is told apart from one that has to be sent.
template<typename T, typename E = Encoding::Default>
bool SerializesSame(const T& a, const T& b, const E& encoding = {})
{
    return Encoder<E, T>::Same(a, b, encoding);
}

template<>
struct Encoder<Encoding::Default, bool>
{
    static constexpr u32 MaxBits(Encoding::Default) { return 1; }

    static void Write(ArchiveWriter& writer, bool value, Encoding::Default)
    {
        writer.WriteBool(value);
    }

    static void Read(ArchiveReader& reader, bool& value, Encoding::Default)
    {
        value = reader.ReadBool();
    }

    static bool Same(bool a, bool b, Encoding::Default)
    {
        return a == b;
    }
};

// Integers at their full width, two's complement.
template<typename T> requires std::is_integral_v<T> && (!std::same_as<T, bool>)
struct Encoder<Encoding::Default, T>
{
    using Unsigned = std::make_unsigned_t<T>;

    static constexpr u32 Bits = static_cast<u32>(sizeof(T) * 8);

    static constexpr u32 MaxBits(Encoding::Default) { return Bits; }

    static void Write(ArchiveWriter& writer, T value, Encoding::Default)
    {
        writer.WriteBits64(static_cast<Unsigned>(value), Bits);
    }

    static void Read(ArchiveReader& reader, T& value, Encoding::Default)
    {
        value = static_cast<T>(static_cast<Unsigned>(reader.ReadBits64(Bits)));
    }

    static bool Same(T a, T b, Encoding::Default)
    {
        return a == b;
    }
};

// IEEE-754 bits. Infinity and NaN are never written, and are malformed when read.
template<typename T> requires std::same_as<T, float> || std::same_as<T, double>
struct Encoder<Encoding::Default, T>
{
    using Bits = std::conditional_t<sizeof(T) == 4, u32, u64>;

    static constexpr u32 Width = static_cast<u32>(sizeof(T) * 8);

    static constexpr u32 MaxBits(Encoding::Default) { return Width; }

    static void Write(ArchiveWriter& writer, T value, Encoding::Default)
    {
        ensure(std::isfinite(value));

        if (!std::isfinite(value))
        {
            writer.SetError();
            return;
        }

        writer.WriteBits64(std::bit_cast<Bits>(value), Width);
    }

    static void Read(ArchiveReader& reader, T& value, Encoding::Default)
    {
        value = std::bit_cast<T>(static_cast<Bits>(reader.ReadBits64(Width)));

        if (!reader.Check(std::isfinite(value)))
        {
            value = 0;
        }
    }

    static bool Same(T a, T b, Encoding::Default)
    {
        return std::bit_cast<Bits>(a) == std::bit_cast<Bits>(b);
    }
};

// Enums as their underlying type. The ECS narrows the ones it knows the names of.
template<typename T> requires std::is_enum_v<T>
struct Encoder<Encoding::Default, T>
{
    using Underlying = std::underlying_type_t<T>;

    static constexpr u32 MaxBits(Encoding::Default) { return Encoder<Encoding::Default, Underlying>::MaxBits({}); }

    static void Write(ArchiveWriter& writer, T value, Encoding::Default)
    {
        Encoder<Encoding::Default, Underlying>::Write(writer, static_cast<Underlying>(value), {});
    }

    static void Read(ArchiveReader& reader, T& value, Encoding::Default)
    {
        Underlying underlying = 0;
        Encoder<Encoding::Default, Underlying>::Read(reader, underlying, {});
        value = static_cast<T>(underlying);
    }

    static bool Same(T a, T b, Encoding::Default)
    {
        return a == b;
    }
};

template<typename T> requires std::same_as<T, u32> || std::same_as<T, u64>
struct Encoder<Encoding::VarUInt, T>
{
    static constexpr u32 CountBits = sizeof(T) == 4 ? 5 : 6;

    static constexpr u32 MaxBits(Encoding::VarUInt) { return CountBits + static_cast<u32>(sizeof(T) * 8); }

    static void Write(ArchiveWriter& writer, T value, Encoding::VarUInt)
    {
        const u32 count = value == 0 ? 1 : static_cast<u32>(std::bit_width(value));

        writer.WriteBits(count - 1, CountBits);
        writer.WriteBits64(value, count);
    }

    // The shortest form only, so a value has one encoding.
    static void Read(ArchiveReader& reader, T& value, Encoding::VarUInt)
    {
        const u32 count = reader.ReadBits(CountBits) + 1;
        value = static_cast<T>(reader.ReadBits64(count));

        if (!reader.Check(count == 1 || static_cast<u32>(std::bit_width(value)) == count))
        {
            value = 0;
        }
    }

    static bool Same(T a, T b, Encoding::VarUInt)
    {
        return a == b;
    }
};

template<typename T> requires std::is_trivially_copyable_v<T>
struct Encoder<Encoding::Raw, T>
{
    static constexpr u32 MaxBits(Encoding::Raw) { return ArchiveAddBits(7, ArchiveMultiplyBits(8, sizeof(T))); }

    static void Write(ArchiveWriter& writer, const T& value, Encoding::Raw)
    {
        writer.SerializeBytes(&value, sizeof(T));
    }

    static void Read(ArchiveReader& reader, T& value, Encoding::Raw)
    {
        reader.SerializeBytes(&value, sizeof(T));
    }

    static bool Same(const T& a, const T& b, Encoding::Raw)
    {
        return std::memcmp(&a, &b, sizeof(T)) == 0;
    }
};

template<typename T>
struct ArchiveInteger
{
    using Type = T;
};

template<typename T> requires std::is_enum_v<T>
struct ArchiveInteger<T>
{
    using Type = std::underlying_type_t<T>;
};

template<typename T> requires (std::is_unsigned_v<T> && !std::same_as<T, bool>) || std::is_enum_v<T>
struct Encoder<Encoding::Bits, T>
{
    using Integer = typename ArchiveInteger<T>::Type;
    using Unsigned = std::make_unsigned_t<Integer>;

    static constexpr u32 Width = static_cast<u32>(sizeof(T) * 8);

    static constexpr u32 MaxBits(const Encoding::Bits& encoding) { return encoding.bits; }

    static void Write(ArchiveWriter& writer, T value, const Encoding::Bits& encoding)
    {
        const u64 bits = static_cast<Unsigned>(static_cast<Integer>(value));
        const bool fits = encoding.bits >= 1 && encoding.bits <= Width && (encoding.bits >= 64 || bits >> encoding.bits == 0);

        ensure(fits, "%llu does not fit in %u bits", static_cast<unsigned long long>(bits), encoding.bits);

        if (!fits)
        {
            writer.SetError();
            return;
        }

        writer.WriteBits64(bits, encoding.bits);
    }

    static void Read(ArchiveReader& reader, T& value, const Encoding::Bits& encoding)
    {
        if (!reader.Check(encoding.bits >= 1 && encoding.bits <= Width))
        {
            value = T{};
            return;
        }

        value = static_cast<T>(static_cast<Integer>(static_cast<Unsigned>(reader.ReadBits64(encoding.bits))));
    }

    static bool Same(T a, T b, const Encoding::Bits&)
    {
        return a == b;
    }
};

template<typename T> requires (std::is_integral_v<T> && !std::same_as<T, bool>) || std::is_enum_v<T>
struct Encoder<Encoding::Range, T>
{
    using Integer = typename ArchiveInteger<T>::Type;

    static constexpr u64 Span(const Encoding::Range& range) { return static_cast<u64>(range.max) - static_cast<u64>(range.min); }

    static constexpr u32 MaxBits(const Encoding::Range& range) { return range.max > range.min ? static_cast<u32>(std::bit_width(Span(range))) : 0; }

    static void Write(ArchiveWriter& writer, T value, const Encoding::Range& range)
    {
        const i64 number = static_cast<i64>(static_cast<Integer>(value));
        const bool fits = range.min <= range.max && number >= range.min && number <= range.max;

        ensure(fits, "%lld is not in [%lld, %lld]", static_cast<long long>(number), static_cast<long long>(range.min), static_cast<long long>(range.max));

        if (!fits)
        {
            writer.SetError();
            return;
        }

        if (const u32 bits = MaxBits(range); bits > 0)
        {
            writer.WriteBits64(static_cast<u64>(number) - static_cast<u64>(range.min), bits);
        }
    }

    // A distance past max, or a value the type cannot hold, is malformed.
    static void Read(ArchiveReader& reader, T& value, const Encoding::Range& range)
    {
        const u32 bits = MaxBits(range);
        const u64 offset = reader.Check(range.min <= range.max) && bits > 0 ? reader.ReadBits64(bits) : 0;
        const i64 number = static_cast<i64>(static_cast<u64>(range.min) + offset);

        if (!reader.Check(offset <= Span(range) && static_cast<i64>(static_cast<Integer>(number)) == number) || reader.IsError())
        {
            value = T{};
            return;
        }

        value = static_cast<T>(static_cast<Integer>(number));
    }

    static bool Same(T a, T b, const Encoding::Range&)
    {
        return a == b;
    }
};

// The number of steps of a quantized range, or zero when the range is not valid. Computed without
// std::ceil, so it is constexpr.
constexpr u64 ArchiveQuantizeSteps(const Encoding::Quantize& quantize)
{
    if (!(quantize.min < quantize.max) || !(quantize.precision > 0.0f))
    {
        return 0;
    }

    const double steps = (static_cast<double>(quantize.max) - static_cast<double>(quantize.min)) / static_cast<double>(quantize.precision);

    if (!(steps < 4294967295.0))
    {
        return 0;
    }

    const u64 whole = static_cast<u64>(steps);
    return static_cast<double>(whole) < steps ? whole + 1 : whole;
}

// The products are kept apart from the sums, and the sums made with std::fma, so contraction
// cannot change the integers or values any compiler produces.
template<>
struct Encoder<Encoding::Quantize, float>
{
    static constexpr u32 MaxBits(const Encoding::Quantize& quantize) { return static_cast<u32>(std::bit_width(ArchiveQuantizeSteps(quantize))); }

    static u32 ToIndex(float value, const Encoding::Quantize& quantize, u64 steps)
    {
        const double min = quantize.min;
        const double max = quantize.max;
        const double clamped = value >= quantize.min ? Math::Min(static_cast<double>(value), max) : min;
        const double scaled = (clamped - min) * (static_cast<double>(steps) / (max - min));

        return static_cast<u32>(Math::Min(std::round(scaled), static_cast<double>(steps)));
    }

    static float ToValue(u32 index, const Encoding::Quantize& quantize, u64 steps)
    {
        if (index == 0)
        {
            return quantize.min;
        }

        if (index >= steps)
        {
            return quantize.max;
        }

        const double step = (static_cast<double>(quantize.max) - static_cast<double>(quantize.min)) / static_cast<double>(steps);
        return static_cast<float>(std::fma(static_cast<double>(index), step, static_cast<double>(quantize.min)));
    }

    static void Write(ArchiveWriter& writer, float value, const Encoding::Quantize& quantize)
    {
        const u64 steps = ArchiveQuantizeSteps(quantize);

        ensure(steps != 0, "Quantize [%f, %f] by %f is not a valid range", quantize.min, quantize.max, quantize.precision);
        ensure(value >= quantize.min && value <= quantize.max, "%f is not in [%f, %f]", value, quantize.min, quantize.max);

        if (steps == 0)
        {
            writer.SetError();
            return;
        }

        writer.WriteBits(ToIndex(value, quantize, steps), static_cast<u32>(std::bit_width(steps)));
    }

    static void Read(ArchiveReader& reader, float& value, const Encoding::Quantize& quantize)
    {
        const u64 steps = ArchiveQuantizeSteps(quantize);
        const u32 index = reader.Check(steps != 0) ? reader.ReadBits(static_cast<u32>(std::bit_width(steps))) : 0;

        if (!reader.Check(index <= steps) || reader.IsError())
        {
            value = 0.0f;
            return;
        }

        value = ToValue(index, quantize, steps);
    }

    static bool Same(float a, float b, const Encoding::Quantize& quantize)
    {
        const u64 steps = ArchiveQuantizeSteps(quantize);
        return steps == 0 || ToIndex(a, quantize, steps) == ToIndex(b, quantize, steps);
    }
};

// Smallest three: the largest component is left out, made positive by flipping the sign of the
// rotation, and restored from the others, which lie within ±1/√2.
template<typename T> requires std::is_floating_point_v<T>
struct Encoder<Encoding::UnitQuat, Math::Quaternion<T>>
{
    static constexpr double Limit = 0.70710678118654752440;

    struct Packed
    {
        u32 largest = 0;
        std::array<u32, 3> indices = {};

        bool operator==(const Packed&) const = default;
    };

    static constexpr bool IsValid(const Encoding::UnitQuat& encoding) { return encoding.bits >= 2 && encoding.bits <= 30; }

    static constexpr u32 MaxBits(const Encoding::UnitQuat& encoding) { return 2 + 3 * encoding.bits; }

    static bool IsFinite(const Math::Quaternion<T>& quaternion)
    {
        return std::isfinite(quaternion.w) && std::isfinite(quaternion.wi) && std::isfinite(quaternion.wj) && std::isfinite(quaternion.wk);
    }

    static Packed Pack(const Math::Quaternion<T>& quaternion, u32 bits)
    {
        std::array<double, 4> components = { quaternion.w, quaternion.wi, quaternion.wj, quaternion.wk };
        const double length = std::sqrt(std::fma(components[0], components[0], std::fma(components[1], components[1], std::fma(components[2], components[2], components[3] * components[3]))));

        if (length > 1e-6 && std::isfinite(length))
        {
            for (double& component : components)
            {
                component /= length;
            }
        }
        else
        {
            components = { 1.0, 0.0, 0.0, 0.0 };
        }

        Packed packed;

        for (u32 index = 1; index < 4; ++index)
        {
            if (std::abs(components[index]) > std::abs(components[packed.largest]))
            {
                packed.largest = index;
            }
        }

        const double sign = components[packed.largest] < 0.0 ? -1.0 : 1.0;
        const double steps = static_cast<double>((1u << bits) - 1);
        const double scale = steps / (2.0 * Limit);

        for (u32 index = 0, slot = 0; index < 4; ++index)
        {
            if (index != packed.largest)
            {
                const double component = std::clamp(components[index] * sign, -Limit, Limit);
                packed.indices[slot++] = static_cast<u32>(Math::Min(std::round((component + Limit) * scale), steps));
            }
        }

        return packed;
    }

    static void Write(ArchiveWriter& writer, const Math::Quaternion<T>& quaternion, const Encoding::UnitQuat& encoding)
    {
        ensure(IsValid(encoding), "UnitQuat takes 2 to 30 bits, not %u", encoding.bits);
        ensure(IsFinite(quaternion));

        if (!IsValid(encoding) || !IsFinite(quaternion))
        {
            writer.SetError();
            return;
        }

        const Packed packed = Pack(quaternion, encoding.bits);
        writer.WriteBits(packed.largest, 2);

        for (u32 index : packed.indices)
        {
            writer.WriteBits(index, encoding.bits);
        }
    }

    // Three components whose squares add up to more than one hold no rotation, and are malformed.
    static void Read(ArchiveReader& reader, Math::Quaternion<T>& quaternion, const Encoding::UnitQuat& encoding)
    {
        quaternion = Math::Quaternion<T>();

        if (!reader.Check(IsValid(encoding)))
        {
            return;
        }

        const u32 largest = reader.ReadBits(2);
        const double step = 2.0 * Limit / static_cast<double>((1u << encoding.bits) - 1);

        std::array<double, 4> components = {};
        double sum = 0.0;

        for (u32 index = 0; index < 4; ++index)
        {
            if (index != largest)
            {
                const double component = std::fma(static_cast<double>(reader.ReadBits(encoding.bits)), step, -Limit);
                components[index] = component;
                sum = std::fma(component, component, sum);
            }
        }

        if (!reader.Check(sum <= 1.0 + 4.0 * step) || reader.IsError())
        {
            return;
        }

        components[largest] = std::sqrt(Math::Max(0.0, 1.0 - sum));

        const double length = std::sqrt(std::fma(components[0], components[0], std::fma(components[1], components[1], std::fma(components[2], components[2], components[3] * components[3]))));

        quaternion = Math::Quaternion<T>(
            static_cast<T>(components[0] / length),
            static_cast<T>(components[1] / length),
            static_cast<T>(components[2] / length),
            static_cast<T>(components[3] / length));
    }

    static bool Same(const Math::Quaternion<T>& a, const Math::Quaternion<T>& b, const Encoding::UnitQuat& encoding)
    {
        if (!IsValid(encoding) || !IsFinite(a) || !IsFinite(b))
        {
            return false;
        }

        return Pack(a, encoding.bits) == Pack(b, encoding.bits);
    }
};

// The elements of a fixed array, a C array or a vector go in the encoding given for it, so an
// encoding for floats packs a float array. Raw copies them whole.
template<typename E, typename T, size_t N> requires (!std::same_as<E, Encoding::Raw>)
struct Encoder<E, std::array<T, N>>
{
    static constexpr u32 MaxBits(const E& encoding) { return ArchiveMultiplyBits(Encoder<E, T>::MaxBits(encoding), N); }

    static void Write(ArchiveWriter& writer, const std::array<T, N>& values, const E& encoding)
    {
        for (const T& value : values)
        {
            Encoder<E, T>::Write(writer, value, encoding);
        }
    }

    static void Read(ArchiveReader& reader, std::array<T, N>& values, const E& encoding)
    {
        for (T& value : values)
        {
            Encoder<E, T>::Read(reader, value, encoding);
        }
    }

    static bool Same(const std::array<T, N>& a, const std::array<T, N>& b, const E& encoding)
    {
        for (size_t index = 0; index < N; ++index)
        {
            if (!Encoder<E, T>::Same(a[index], b[index], encoding))
            {
                return false;
            }
        }

        return true;
    }
};

template<typename E, typename T, size_t N> requires (!std::same_as<E, Encoding::Raw>)
struct Encoder<E, T[N]>
{
    static constexpr u32 MaxBits(const E& encoding) { return ArchiveMultiplyBits(Encoder<E, T>::MaxBits(encoding), N); }

    static void Write(ArchiveWriter& writer, const T (&values)[N], const E& encoding)
    {
        for (const T& value : values)
        {
            Encoder<E, T>::Write(writer, value, encoding);
        }
    }

    static void Read(ArchiveReader& reader, T (&values)[N], const E& encoding)
    {
        for (T& value : values)
        {
            Encoder<E, T>::Read(reader, value, encoding);
        }
    }

    static bool Same(const T (&a)[N], const T (&b)[N], const E& encoding)
    {
        for (size_t index = 0; index < N; ++index)
        {
            if (!Encoder<E, T>::Same(a[index], b[index], encoding))
            {
                return false;
            }
        }

        return true;
    }
};

template<typename E, typename T, size_t N> requires (!std::same_as<E, Encoding::Raw>)
struct Encoder<E, Math::Vector<T, N>>
{
    static constexpr u32 MaxBits(const E& encoding) { return ArchiveMultiplyBits(Encoder<E, T>::MaxBits(encoding), N); }

    static void Write(ArchiveWriter& writer, const Math::Vector<T, N>& vector, const E& encoding)
    {
        Encoder<E, T[N]>::Write(writer, vector.data, encoding);
    }

    static void Read(ArchiveReader& reader, Math::Vector<T, N>& vector, const E& encoding)
    {
        Encoder<E, T[N]>::Read(reader, vector.data, encoding);
    }

    static bool Same(const Math::Vector<T, N>& a, const Math::Vector<T, N>& b, const E& encoding)
    {
        return Encoder<E, T[N]>::Same(a.data, b.data, encoding);
    }
};

// The four components as they are.
template<typename T>
struct Encoder<Encoding::Default, Math::Quaternion<T>>
{
    static constexpr u32 MaxBits(Encoding::Default) { return ArchiveMultiplyBits(Encoder<Encoding::Default, T>::MaxBits({}), 4); }

    static void Write(ArchiveWriter& writer, const Math::Quaternion<T>& quaternion, Encoding::Default)
    {
        Encoder<Encoding::Default, T[4]>::Write(writer, quaternion.Data, {});
    }

    static void Read(ArchiveReader& reader, Math::Quaternion<T>& quaternion, Encoding::Default)
    {
        Encoder<Encoding::Default, T[4]>::Read(reader, quaternion.Data, {});
    }

    static bool Same(const Math::Quaternion<T>& a, const Math::Quaternion<T>& b, Encoding::Default)
    {
        return Encoder<Encoding::Default, T[4]>::Same(a.Data, b.Data, {});
    }
};

template<Serializable T>
struct Encoder<Encoding::Default, T>
{
    static constexpr u32 MaxBits(Encoding::Default)
    {
        if constexpr (requires { Serializer<T>::MaxBits; })
        {
            return Serializer<T>::MaxBits;
        }
        else if constexpr (requires { T::MaxBits; })
        {
            return T::MaxBits;
        }
        else
        {
            return ArchiveUnbounded;
        }
    }

    static void Write(ArchiveWriter& writer, const T& value, Encoding::Default)
    {
        if constexpr (HasSerializer<T>)
        {
            Serializer<T>::Serialize(writer, value);
        }
        else
        {
            T::Serialize(writer, value);
        }
    }

    static void Read(ArchiveReader& reader, T& value, Encoding::Default)
    {
        if constexpr (HasSerializer<T>)
        {
            Serializer<T>::Serialize(reader, value);
        }
        else
        {
            T::Serialize(reader, value);
        }
    }

    // Writes both, unless the type says how to compare. A type with no MaxBits has to.
    static bool Same(const T& a, const T& b, Encoding::Default)
    {
        if constexpr (requires { Serializer<T>::Same(a, b); })
        {
            return Serializer<T>::Same(a, b);
        }
        else if constexpr (requires { T::Same(a, b); })
        {
            return T::Same(a, b);
        }
        else
        {
            constexpr u32 Bits = MaxBits({});

            static_assert(Bits <= 8192, "Comparing this type writes it twice, which needs a MaxBits of at most 8192, or a static Same(a, b)");

            std::array<u8, (Bits + 7) / 8> first = {};
            std::array<u8, (Bits + 7) / 8> second = {};
            ArchiveWriter first_writer{ std::span<u8>(first) };
            ArchiveWriter second_writer{ std::span<u8>(second) };

            Write(first_writer, a, {});
            Write(second_writer, b, {});
            first_writer.Finish();
            second_writer.Finish();

            return !first_writer.IsError() && !second_writer.IsError()
                && first_writer.GetBitsWritten() == second_writer.GetBitsWritten()
                && first == second;
        }
    }
};

// Strings and vectors: a VarUInt count, then the bytes or elements. A count read past the limit,
// or past what the rest of the buffer can hold, is malformed, and nothing is allocated for it.
inline constexpr u64 ArchiveNoLimit = ~0ull;

struct ArchiveSequence
{
    // Integers in their default encoding, and anything raw, are copied whole from the next byte.
    template<typename E, typename T>
    static constexpr bool IsBulk = (std::same_as<E, Encoding::Default> && std::is_integral_v<T> && !std::same_as<T, bool>)
        || (std::same_as<E, Encoding::Raw> && std::is_trivially_copyable_v<T>);

    static bool WriteCount(ArchiveWriter& writer, u64 count, u64 max)
    {
        ensure(count <= max);

        if (count > max)
        {
            writer.SetError();
            return false;
        }

        Encoder<Encoding::VarUInt, u64>::Write(writer, count, {});
        return true;
    }

    template<typename Text>
    static void WriteString(ArchiveWriter& writer, const Text& text, u64 max)
    {
        if (WriteCount(writer, text.size(), max))
        {
            writer.SerializeBytes(text.data(), text.size());
        }
    }

    template<typename Text>
    static void ReadString(ArchiveReader& reader, Text& text, u64 max)
    {
        u64 length = 0;
        Encoder<Encoding::VarUInt, u64>::Read(reader, length, {});
        reader.Align();

        if (!reader.Check(length <= max && length <= reader.GetBitsRemaining() / 8))
        {
            text.clear();
            return;
        }

        text.resize(length);
        reader.SerializeBytes(text.data(), length);
    }

    template<typename E, typename T>
    static void WriteVector(ArchiveWriter& writer, const std::vector<T>& values, u64 max, const E& encoding)
    {
        if (!WriteCount(writer, values.size(), max))
        {
            return;
        }

        if constexpr (IsBulk<E, T>)
        {
            writer.SerializeBytes(values.data(), values.size() * sizeof(T));
        }
        else
        {
            for (const T& value : values)
            {
                Encoder<E, T>::Write(writer, value, encoding);
            }
        }
    }

    // An element takes at least a bit, so the count is never more than the bits left.
    template<typename E, typename T>
    static void ReadVector(ArchiveReader& reader, std::vector<T>& values, u64 max, const E& encoding)
    {
        u64 count = 0;
        Encoder<Encoding::VarUInt, u64>::Read(reader, count, {});

        const u64 limit = IsBulk<E, T> ? reader.GetBitsRemaining() / (sizeof(T) * 8) : reader.GetBitsRemaining();

        if (!reader.Check(count <= max && count <= limit))
        {
            values.clear();
            return;
        }

        values.resize(count);

        if constexpr (IsBulk<E, T>)
        {
            reader.SerializeBytes(values.data(), count * sizeof(T));
        }
        else
        {
            for (T& value : values)
            {
                Encoder<E, T>::Read(reader, value, encoding);
            }
        }

        if (reader.IsError())
        {
            values.clear();
        }
    }
};

template<>
struct Encoder<Encoding::Default, std::string>
{
    static constexpr u32 MaxBits(Encoding::Default) { return ArchiveUnbounded; }

    static void Write(ArchiveWriter& writer, const std::string& text, Encoding::Default)
    {
        ArchiveSequence::WriteString(writer, text, ArchiveNoLimit);
    }

    static void Read(ArchiveReader& reader, std::string& text, Encoding::Default)
    {
        ArchiveSequence::ReadString(reader, text, ArchiveNoLimit);
    }

    static bool Same(const std::string& a, const std::string& b, Encoding::Default)
    {
        return a == b;
    }
};

template<typename E, typename T>
struct Encoder<E, std::vector<T>>
{
    static constexpr u32 MaxBits(const E&) { return ArchiveUnbounded; }

    static void Write(ArchiveWriter& writer, const std::vector<T>& values, const E& encoding)
    {
        ArchiveSequence::WriteVector(writer, values, ArchiveNoLimit, encoding);
    }

    static void Read(ArchiveReader& reader, std::vector<T>& values, const E& encoding)
    {
        ArchiveSequence::ReadVector(reader, values, ArchiveNoLimit, encoding);
    }

    static bool Same(const std::vector<T>& a, const std::vector<T>& b, const E& encoding)
    {
        if (a.size() != b.size())
        {
            return false;
        }

        for (size_t index = 0; index < a.size(); ++index)
        {
            if (!Encoder<E, T>::Same(a[index], b[index], encoding))
            {
                return false;
            }
        }

        return true;
    }
};

// A string or vector and the most it may hold, which is what a packet from someone else needs:
//     archive.Serialize(Bounded(player.name, 32));
//     archive.Serialize(Bounded(scores, 16, Encoding::VarUInt{}));
template<typename Container, typename E>
struct BoundedRef
{
    static constexpr bool IsArchiveWrapper = true;

    Container& value;
    u64 max;
    E encoding;
};

template<typename Container, typename E = Encoding::Default>
BoundedRef<Container, E> Bounded(Container& value, u64 max, const E& encoding = {})
{
    return { value, max, encoding };
}

template<typename Container, typename E>
struct Encoder<Encoding::Default, BoundedRef<Container, E>>
{
    static constexpr bool IsString = std::same_as<std::remove_const_t<Container>, std::string>;

    static_assert(!IsString || std::same_as<E, Encoding::Default>, "A string takes no encoding");

    static void Write(ArchiveWriter& writer, const BoundedRef<Container, E>& bounded, Encoding::Default)
    {
        if constexpr (IsString)
        {
            ArchiveSequence::WriteString(writer, bounded.value, bounded.max);
        }
        else
        {
            ArchiveSequence::WriteVector(writer, bounded.value, bounded.max, bounded.encoding);
        }
    }

    static void Read(ArchiveReader& reader, BoundedRef<Container, E>& bounded, Encoding::Default)
    {
        if constexpr (IsString)
        {
            ArchiveSequence::ReadString(reader, bounded.value, bounded.max);
        }
        else
        {
            ArchiveSequence::ReadVector(reader, bounded.value, bounded.max, bounded.encoding);
        }
    }
};
