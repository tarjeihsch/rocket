#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>
#include <span>
#include <string_view>
#include <vector>

#include <ECS.h>

// Measured as the engine is built, so NDEBUG stays as it is and the checks are this, not assert.
static void Require(bool condition, const char* what)
{
    if (!condition)
    {
        std::fprintf(stderr, "Failed: %s\n", what);
        std::exit(1);
    }
}

// Every allocation in the program is counted, so a loop can say how many it made.
static std::atomic<u64> g_allocations = 0;

void* operator new(size_t size)
{
    ++g_allocations;

    if (void* memory = std::malloc(size == 0 ? 1 : size))
    {
        return memory;
    }

    throw std::bad_alloc();
}

void* operator new[](size_t size)
{
    return operator new(size);
}

void* operator new(size_t size, const std::nothrow_t&) noexcept
{
    ++g_allocations;
    return std::malloc(size == 0 ? 1 : size);
}

void* operator new[](size_t size, const std::nothrow_t&) noexcept
{
    return operator new(size, std::nothrow);
}

void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, size_t) noexcept { std::free(memory); }
void operator delete[](void* memory, size_t) noexcept { std::free(memory); }

// The components of the multiplayer plan, with the encodings it gives them, to measure what they
// take on the wire.
struct BenchTransform
{
    Vector3 position;
    Quaternion rotation;
    Vector3 scale = Vector3(1.0f, 1.0f, 1.0f);
};

template<> struct ComponentMetadata<BenchTransform>
{
    static constexpr std::string_view ComponentName = "transform";

    static constexpr auto replicated = std::tuple{
        NetField{ "position", &BenchTransform::position, Encoding::Quantize{ -2048.0f, 2048.0f, 0.001f } },
        NetField{ "rotation", &BenchTransform::rotation, Encoding::UnitQuat{ 12 } },
        NetField{ "scale", &BenchTransform::scale, Encoding::Quantize{ 0.0f, 64.0f, 0.001f } },
    };
};

struct BenchPhysicsState
{
    Vector3 position;
    Quaternion rotation;
    Vector3 linear_velocity;
    Vector3 angular_velocity;
    bool at_rest = false;
    u8 teleport = 0;
};

template<> struct ComponentMetadata<BenchPhysicsState>
{
    static constexpr std::string_view ComponentName = "net_physics_state";

    static constexpr auto replicated = std::tuple{
        NetField{ "position", &BenchPhysicsState::position, Encoding::Quantize{ -2048.0f, 2048.0f, 0.001f } },
        NetField{ "rotation", &BenchPhysicsState::rotation, Encoding::UnitQuat{ 10 } },
        NetField{ "linear_velocity", &BenchPhysicsState::linear_velocity, Encoding::Quantize{ -128.0f, 128.0f, 0.01f } },
        NetField{ "angular_velocity", &BenchPhysicsState::angular_velocity, Encoding::Quantize{ -32.0f, 32.0f, 0.01f } },
        NetField{ "at_rest", &BenchPhysicsState::at_rest },
        NetField{ "teleport", &BenchPhysicsState::teleport, Encoding::Bits{ 2 } },
    };
};

struct BenchIdentity
{
    u8 owner = 0xFF;
    u8 flags = 0;
};

template<> struct ComponentMetadata<BenchIdentity>
{
    static constexpr std::string_view ComponentName = "net_identity";

    static constexpr auto replicated = std::tuple{
        NetField{ "owner", &BenchIdentity::owner },
        NetField{ "flags", &BenchIdentity::flags, Encoding::Bits{ 2 } },
    };
};

struct BenchWheel
{
    ActorID vehicle = InvalidActorID;
    u8 wheel = 0;
    bool flipped = false;
};

template<> struct ComponentMetadata<BenchWheel>
{
    static constexpr std::string_view ComponentName = "vehicle_wheel";

    static constexpr auto replicated = std::tuple{
        NetField{ "vehicle", &BenchWheel::vehicle, NetActorRef{} },
        NetField{ "wheel", &BenchWheel::wheel, Encoding::Range{ 0, 7 } },
        NetField{ "flipped", &BenchWheel::flipped },
    };
};

struct BenchVisualState
{
    u8 steer = 0;
    std::array<u8, 4> compression = {};
    std::array<u8, 4> spin = {};
};

template<> struct ComponentMetadata<BenchVisualState>
{
    static constexpr std::string_view ComponentName = "vehicle_visual_state";

    static constexpr auto replicated = std::tuple{
        NetField{ "steer", &BenchVisualState::steer },
        NetField{ "compression", &BenchVisualState::compression },
        NetField{ "spin", &BenchVisualState::spin },
    };
};

namespace
{
    using Clock = std::chrono::steady_clock;

    // Short loops, for a run under ctest, which checks the allocations and not the times.
    bool g_check_only = false;

    // Results go here, so no loop is optimized away.
    volatile u64 g_sink = 0;

    const NetActorMap BenchMap = {
        .to_net = [](ActorID actor) { return actor; },
        .to_local = [](u32 id) { return static_cast<ActorID>(id); },
        .id_bits = 20,
    };

    struct Result
    {
        double seconds;
        u64 allocations;
    };

    // The best of several runs of the loop, and the allocations of one run.
    template<typename Function>
    Result Measure(Function&& function)
    {
        const u32 runs = g_check_only ? 1 : 7;
        double best = 1e30;
        u64 allocations = 0;

        for (u32 run = 0; run < runs; ++run)
        {
            const u64 allocations_before = g_allocations.load();
            const Clock::time_point start = Clock::now();

            function();

            const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
            best = (std::min)(best, seconds);
            allocations = g_allocations.load() - allocations_before;
        }

        return { best, allocations };
    }

    void PrintHeader(const char* title)
    {
        std::printf("\n%s\n", title);
    }

    void PrintRate(const char* name, double amount, const char* unit, const Result& result)
    {
        std::printf("  %-44s %10.2f %-8s %6llu allocations\n", name, amount / result.seconds, unit, static_cast<unsigned long long>(result.allocations));
    }

    void PrintTime(const char* name, double nanoseconds, const char* unit, const Result& result)
    {
        std::printf("  %-44s %10.2f %-8s %6llu allocations\n", name, nanoseconds, unit, static_cast<unsigned long long>(result.allocations));
    }

    u32 Scaled(u32 count)
    {
        return g_check_only ? (std::max)(count / 1000, 1u) : count;
    }
}

struct BenchField
{
    u32 value;
    u32 bits;
};

static void BenchBits()
{
    PrintHeader("Bits, mixed widths of 1 to 32");

    std::mt19937 random(71);
    std::vector<BenchField> fields(Scaled(4000000));
    u64 total_bits = 0;

    for (BenchField& field : fields)
    {
        field.bits = random() % 32 + 1;
        field.value = static_cast<u32>(random() & ArchiveLowBits(field.bits));
        total_bits += field.bits;
    }

    std::vector<u8> buffer((total_bits + 7) / 8 + 8);

    const Result write = Measure([&]
    {
        ArchiveWriter writer{ std::span<u8>(buffer) };

        for (const BenchField& field : fields)
        {
            writer.WriteBits(field.value, field.bits);
        }

        g_sink = g_sink + writer.Finish().size();
    });

    Require(write.allocations == 0, "no allocations on a span");
    PrintRate("WriteBits, span", static_cast<double>(total_bits) / 1e9, "Gbit/s", write);

    const Result read = Measure([&]
    {
        ArchiveReader reader(buffer);
        u32 sum = 0;

        for (const BenchField& field : fields)
        {
            sum += reader.ReadBits(field.bits);
        }

        g_sink = g_sink + sum;
    });

    Require(read.allocations == 0, "no allocations on a span");
    PrintRate("ReadBits", static_cast<double>(total_bits) / 1e9, "Gbit/s", read);

    // The vector keeps its capacity between runs, so it only grows within it.
    std::vector<u8> storage;
    storage.reserve(buffer.size() * 2 + 64);

    const Result vector_write = Measure([&]
    {
        storage.clear();
        ArchiveWriter writer(storage);

        for (const BenchField& field : fields)
        {
            writer.WriteBits(field.value, field.bits);
        }

        g_sink = g_sink + writer.Finish().size();
    });

    PrintRate("WriteBits, vector with capacity", static_cast<double>(total_bits) / 1e9, "Gbit/s", vector_write);

    // The same packing with no checks at all, which is what the checks are measured against.
    const Result unchecked = Measure([&]
    {
        u8* out = buffer.data();
        u64 scratch = 0;
        u32 offset = 0;

        for (const BenchField& field : fields)
        {
            scratch |= static_cast<u64>(field.value) << offset;
            offset += field.bits;

            if (offset >= 32)
            {
                const u32 word = static_cast<u32>(scratch);
                std::memcpy(out, &word, sizeof(word));
                out += 4;
                scratch >>= 32;
                offset -= 32;
            }
        }

        g_sink = g_sink + static_cast<u64>(out - buffer.data());
    });

    PrintRate("Unchecked packing, for comparison", static_cast<double>(total_bits) / 1e9, "Gbit/s", unchecked);
}

static void BenchBytes()
{
    PrintHeader("Bulk bytes");

    const size_t size = Scaled(64u << 20);
    std::vector<u8> source(size, 0x5A);
    std::vector<u8> buffer(size + 16);
    std::vector<u8> target(size);

    const Result memory = Measure([&]
    {
        std::memcpy(buffer.data(), source.data(), size);
        g_sink = g_sink + buffer[size / 2];
    });

    PrintRate("memcpy", static_cast<double>(size) / 1e9, "GB/s", memory);

    const Result write = Measure([&]
    {
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer.SerializeBytes(source.data(), size);
        g_sink = g_sink + writer.Finish().size();
    });

    Require(write.allocations == 0, "no allocations on a span");
    PrintRate("SerializeBytes, write", static_cast<double>(size) / 1e9, "GB/s", write);

    const Result offset_write = Measure([&]
    {
        ArchiveWriter writer{ std::span<u8>(buffer) };
        writer.WriteBits(1, 3);
        writer.SerializeBytes(source.data(), size);
        g_sink = g_sink + writer.Finish().size();
    });

    Require(offset_write.allocations == 0, "no allocations on a span");
    PrintRate("SerializeBytes, write after 3 bits", static_cast<double>(size) / 1e9, "GB/s", offset_write);

    const Result read = Measure([&]
    {
        ArchiveReader reader(std::span<const u8>(buffer).first(size));
        reader.SerializeBytes(target.data(), size);
        g_sink = g_sink + target[size / 2];
    });

    Require(read.allocations == 0, "no allocations on a span");
    PrintRate("SerializeBytes, read", static_cast<double>(size) / 1e9, "GB/s", read);
}

static void BenchEncodings()
{
    PrintHeader("Encodings, one value each");

    const u32 count = Scaled(1000000);
    std::mt19937 random(79);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);

    std::vector<float> floats(count);
    std::vector<float> nudged(count);
    std::vector<Quaternion> rotations(count);
    std::vector<Quaternion> turned(count);

    for (u32 index = 0; index < count; ++index)
    {
        floats[index] = unit(random) * 2000.0f;
        nudged[index] = floats[index] + 0.0001f;
        rotations[index] = Quaternion(unit(random), unit(random), unit(random), unit(random)).Normalize();
        turned[index] = Quaternion(rotations[index].w + 0.0001f, rotations[index].wi, rotations[index].wj, rotations[index].wk).Normalize();
    }

    const Encoding::Quantize position{ -2048.0f, 2048.0f, 0.001f };
    std::vector<u8> buffer(static_cast<size_t>(count) * 8 + 8);

    const Result raw = Measure([&]
    {
        ArchiveWriter writer{ std::span<u8>(buffer) };

        for (float value : floats)
        {
            writer.Serialize(value);
        }

        g_sink = g_sink + writer.Finish().size();
    });

    PrintTime("Write a float", raw.seconds * 1e9 / count, "ns each", raw);

    const Result quantize = Measure([&]
    {
        ArchiveWriter writer{ std::span<u8>(buffer) };

        for (float value : floats)
        {
            writer.Serialize(value, position);
        }

        g_sink = g_sink + writer.Finish().size();
    });

    PrintTime("Write a float, Quantize", quantize.seconds * 1e9 / count, "ns each", quantize);

    const Result unitquat = Measure([&]
    {
        ArchiveWriter writer{ std::span<u8>(buffer) };

        for (const Quaternion& rotation : rotations)
        {
            writer.Serialize(rotation, Encoding::UnitQuat{});
        }

        g_sink = g_sink + writer.Finish().size();
    });

    PrintTime("Write a rotation, UnitQuat", unitquat.seconds * 1e9 / count, "ns each", unitquat);

    const Result same_float = Measure([&]
    {
        u32 same = 0;

        for (u32 index = 0; index < count; ++index)
        {
            same += SerializesSame(floats[index], nudged[index], position) ? 1 : 0;
        }

        g_sink = g_sink + same;
    });

    PrintTime("Same for a float, Quantize", same_float.seconds * 1e9 / count, "ns each", same_float);

    const Result same_rotation = Measure([&]
    {
        u32 same = 0;

        for (u32 index = 0; index < count; ++index)
        {
            same += SerializesSame(rotations[index], turned[index], Encoding::UnitQuat{}) ? 1 : 0;
        }

        g_sink = g_sink + same;
    });

    PrintTime("Same for a rotation, UnitQuat", same_rotation.seconds * 1e9 / count, "ns each", same_rotation);
}

static void WriteTransformDirect(ArchiveWriter& writer, const BenchTransform& transform)
{
    writer.Serialize(transform.position, Encoding::Quantize{ -2048.0f, 2048.0f, 0.001f });
    writer.Serialize(transform.rotation, Encoding::UnitQuat{ 12 });
    writer.Serialize(transform.scale, Encoding::Quantize{ 0.0f, 64.0f, 0.001f });
}

static void BenchCodec()
{
    PrintHeader("A transform: position, rotation and scale");

    const ComponentNetCodec codec = ECS::MakeNetCodec<BenchTransform>();
    const u32 count = Scaled(10000) * 10;

    std::mt19937 random(73);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    std::vector<BenchTransform> transforms(count);

    for (BenchTransform& transform : transforms)
    {
        transform.position = Vector3(unit(random) * 2000.0f, unit(random) * 100.0f, unit(random) * 2000.0f);
        transform.rotation = Quaternion(unit(random), unit(random), unit(random), unit(random)).Normalize();
        transform.scale = Vector3(1.0f + unit(random) * 0.5f, 1.0f, 1.0f);
    }

    std::vector<u8> buffer(static_cast<size_t>(count) * ((codec.max_bits + 7) / 8 + 1));

    const Result direct = Measure([&]
    {
        ArchiveWriter writer{ std::span<u8>(buffer) };

        for (const BenchTransform& transform : transforms)
        {
            WriteTransformDirect(writer, transform);
        }

        g_sink = g_sink + writer.Finish().size();
    });

    Require(direct.allocations == 0, "no allocations on a span");
    PrintTime("Write, direct calls", direct.seconds * 1e9 / count, "ns each", direct);

    const Result erased = Measure([&]
    {
        ArchiveWriter writer{ std::span<u8>(buffer) };

        for (const BenchTransform& transform : transforms)
        {
            codec.write(writer, &transform, 0b111, BenchMap);
        }

        g_sink = g_sink + writer.Finish().size();
    });

    Require(erased.allocations == 0, "no allocations on a span");
    PrintTime("Write, through the codec", erased.seconds * 1e9 / count, "ns each", erased);

    const Result one_field = Measure([&]
    {
        ArchiveWriter writer{ std::span<u8>(buffer) };

        for (const BenchTransform& transform : transforms)
        {
            codec.write(writer, &transform, 0b001, BenchMap);
        }

        g_sink = g_sink + writer.Finish().size();
    });

    Require(one_field.allocations == 0, "no allocations on a span");
    PrintTime("Write the position only, through the codec", one_field.seconds * 1e9 / count, "ns each", one_field);

    std::vector<BenchTransform> read_back(count);

    const Result read = Measure([&]
    {
        ArchiveReader reader(buffer);

        for (BenchTransform& transform : read_back)
        {
            codec.read(reader, &transform, 0b001, BenchMap);
        }

        g_sink = g_sink + static_cast<u64>(read_back[count / 2].position.x);
    });

    Require(read.allocations == 0, "no allocations on a span");
    PrintTime("Read the position only, through the codec", read.seconds * 1e9 / count, "ns each", read);

    {
        ArchiveWriter writer{ std::span<u8>(buffer) };

        for (const BenchTransform& transform : transforms)
        {
            codec.write(writer, &transform, 0b111, BenchMap);
        }

        writer.Finish();
    }

    const Result read_all = Measure([&]
    {
        ArchiveReader reader(buffer);

        for (BenchTransform& transform : read_back)
        {
            codec.read(reader, &transform, 0b111, BenchMap);
        }

        g_sink = g_sink + static_cast<u64>(read_back[count / 2].position.x);
    });

    Require(read_all.allocations == 0, "no allocations on a span");
    PrintTime("Read every field, through the codec", read_all.seconds * 1e9 / count, "ns each", read_all);

    // A tenth of the transforms move by more than the precision before each pass.
    std::vector<BenchTransform> shadows = transforms;
    const u32 passes = g_check_only ? 1 : 100;
    u64 changed = 0;

    const Result detect = Measure([&]
    {
        for (u32 pass = 0; pass < passes; ++pass)
        {
            for (u32 index = pass % 10; index < count; index += 10)
            {
                transforms[index].position.x += transforms[index].position.x < 0.0f ? 0.5f : -0.5f;
            }

            for (u32 index = 0; index < count; ++index)
            {
                changed += std::popcount(codec.detect(&transforms[index], &shadows[index]));
            }
        }

        g_sink = g_sink + changed;
    });

    Require(detect.allocations == 0, "no allocations on a span");
    PrintTime("detect, a tenth changed", detect.seconds * 1e9 / (static_cast<double>(count) * passes), "ns each", detect);
}

template<typename T>
static void PrintComponentBits(const char* name)
{
    const ComponentNetCodec codec = ECS::MakeNetCodec<T>();
    std::printf("  %-44s %10u bits  %3u fields\n", name, codec.max_bits, codec.field_count);
}

static void BenchSizes()
{
    PrintHeader("The multiplayer plan's components, every field at most");

    PrintComponentBits<BenchTransform>("Transform");
    PrintComponentBits<BenchPhysicsState>("NetPhysicsState");
    PrintComponentBits<BenchIdentity>("NetIdentity");
    PrintComponentBits<BenchWheel>("VehicleWheelComponent");
    PrintComponentBits<BenchVisualState>("VehicleVisualState");

    // A moving body's update: the entity header (index, kind, no change of components, a dirty
    // mask of 16 components, the physics state's field mask) and the state's fields.
    const u32 header = 12 + 2 + 1 + 16 + 6;
    const u32 update = header + ECS::MakeNetCodec<BenchPhysicsState>().max_bits;
    std::printf("  %-44s %10u bits, %.1f kbps for 20 bodies at 30 Hz\n", "A moving body's update", update, update * 20.0 * 30.0 / 1000.0);
}

int main(int argc, char** argv)
{
    g_check_only = argc > 1 && std::string_view(argv[1]) == "--check";

    BenchBits();
    BenchBytes();
    BenchEncodings();
    BenchCodec();
    BenchSizes();

    std::printf("\n%s\n", g_check_only ? "Archive bench checked: no allocations on a span" : "Archive bench done");
    return 0;
}
