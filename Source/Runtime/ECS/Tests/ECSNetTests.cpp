// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <algorithm>
#include <array>
#include <assert.h>
#include <cmath>
#include <cstdio>
#include <random>
#include <span>
#include <string_view>
#include <vector>

#include <ECS.h>

enum class Mode : u8
{
    Off,
    Idle,
    Run,
};

template<> struct ECSEnum<Mode>
{
    static constexpr std::array names = { std::string_view("off"), std::string_view("idle"), std::string_view("run") };
};

// A component with a field for every kind of encoding, and every hook.
struct Body
{
    Vector3 position;
    Quaternion rotation;
    float speed = 0.0f;
    u32 lap = 0;
    bool visible = false;
    Mode mode = Mode::Off;
    ActorID target = InvalidActorID;
    std::array<float, 4> wheels = {};
    ActorID leader = InvalidActorID;
    u16 local = 0;

    inline static float created_speed = -1.0f;
    inline static u32 simulation = 0;
};

namespace BodyFields
{
    enum : u32
    {
        Position = 1u << 0,
        Rotation = 1u << 1,
        Speed = 1u << 2,
        Lap = 1u << 3,
        Visible = 1u << 4,
        Mode = 1u << 5,
        Target = 1u << 6,
        Wheels = 1u << 7,
        Leader = 1u << 8,
        All = (1u << 9) - 1,
    };
}

constexpr Encoding::Quantize BodyPosition{ -100.0f, 100.0f, 0.01f };
constexpr Encoding::Quantize BodySpeed{ 0.0f, 50.0f, 0.1f };
constexpr Encoding::Quantize BodyWheel{ -1.0f, 1.0f, 0.01f };

template<> struct ComponentMetadata<Body>
{
    static constexpr std::string_view ComponentName = "body";

    static constexpr auto replicated = std::tuple{
        NetField{ "position", &Body::position, BodyPosition },
        NetField{ "rotation", &Body::rotation, Encoding::UnitQuat{} },
        NetField{ "speed", &Body::speed, BodySpeed },
        NetField{ "lap", &Body::lap, Encoding::VarUInt{} },
        NetField{ "visible", &Body::visible },
        NetField{ "mode", &Body::mode },
        NetField{ "target", &Body::target, NetActorRef{} },
        NetField{ "wheels", &Body::wheels, BodyWheel },
        NetField{ "leader", &Body::leader, NetActorRef{} },
    };

    static constexpr NetPolicy Replication = NetPolicy::SkipOwner;

    static bool NetCondition(ActorID, const Body& body) { return body.visible; }

    static void NetSaveState(ActorID, const Body&, ArchiveWriter& writer) { writer.Serialize(Body::simulation); }
    static void NetRestoreState(ActorID, Body&, ArchiveReader& reader) { reader.Serialize(Body::simulation); }

    static void OnCreate(ActorID, Body& body) { Body::created_speed = body.speed; }
};

// Replicated by its presence alone.
struct Tag
{
};

template<> struct ComponentMetadata<Tag>
{
    static constexpr std::string_view ComponentName = "tag";
    static constexpr auto replicated = std::tuple{};
};

// Not replicated.
struct Plain
{
    int value;
};

template<> struct ComponentMetadata<Plain>
{
    static constexpr std::string_view ComponentName = "plain";
};

// Variants of one component, whose schema hashes have to differ from each other's.
struct Probe
{
    float a = 0.0f;
    float b = 0.0f;
};

struct ProbeOther : Probe {};
struct ProbePrecision : Probe {};
struct ProbeName : Probe {};
struct ProbeOrder : Probe {};
struct ProbePolicy : Probe {};

template<> struct ComponentMetadata<Probe>
{
    static constexpr std::string_view ComponentName = "probe";
    static constexpr auto replicated = std::tuple{ NetField{ "a", &Probe::a, Encoding::Quantize{ 0.0f, 1.0f, 0.01f } }, NetField{ "b", &Probe::b } };
};

template<> struct ComponentMetadata<ProbeOther>
{
    static constexpr std::string_view ComponentName = "probe";
    static constexpr auto replicated = std::tuple{ NetField{ "a", &ProbeOther::a, Encoding::Quantize{ 0.0f, 1.0f, 0.01f } }, NetField{ "b", &ProbeOther::b } };
};

template<> struct ComponentMetadata<ProbePrecision>
{
    static constexpr std::string_view ComponentName = "probe";
    static constexpr auto replicated = std::tuple{ NetField{ "a", &ProbePrecision::a, Encoding::Quantize{ 0.0f, 1.0f, 0.02f } }, NetField{ "b", &ProbePrecision::b } };
};

template<> struct ComponentMetadata<ProbeName>
{
    static constexpr std::string_view ComponentName = "probe";
    static constexpr auto replicated = std::tuple{ NetField{ "a", &ProbeName::a, Encoding::Quantize{ 0.0f, 1.0f, 0.01f } }, NetField{ "c", &ProbeName::b } };
};

template<> struct ComponentMetadata<ProbeOrder>
{
    static constexpr std::string_view ComponentName = "probe";
    static constexpr auto replicated = std::tuple{ NetField{ "b", &ProbeOrder::b }, NetField{ "a", &ProbeOrder::a, Encoding::Quantize{ 0.0f, 1.0f, 0.01f } } };
};

template<> struct ComponentMetadata<ProbePolicy>
{
    static constexpr std::string_view ComponentName = "probe";
    static constexpr auto replicated = std::tuple{ NetField{ "a", &ProbePolicy::a, Encoding::Quantize{ 0.0f, 1.0f, 0.01f } }, NetField{ "b", &ProbePolicy::b } };
    static constexpr NetPolicy Replication = NetPolicy::OwnerOnly;
};

namespace
{
    // Actors below 100 have the network ID 1000 more than theirs.
    const NetActorMap TestMap = {
        .to_net = [](ActorID actor) { return actor < 100 ? actor + 1000 : NetNoActor; },
        .to_local = [](u32 id) { return id >= 1000 && id < 1100 ? id - 1000 : InvalidActorID; },
        .id_bits = 12,
    };

    const ComponentNetCodec& GetCodec()
    {
        const ComponentNetCodec* codec = g_components<Body>.storage.net;
        assert(codec != nullptr);
        return *codec;
    }

    Body RandomBody(std::mt19937& random)
    {
        std::uniform_real_distribution<float> unit(-1.0f, 1.0f);

        Body body;
        body.position = Vector3(unit(random) * 99.0f, unit(random) * 99.0f, unit(random) * 99.0f);
        body.rotation = Quaternion(unit(random), unit(random), unit(random), unit(random)).Normalize();
        body.speed = (unit(random) + 1.0f) * 24.0f;
        body.lap = random() % 1000;
        body.visible = random() % 2 == 0;
        body.mode = static_cast<Mode>(random() % 3);
        body.target = random() % 4 == 0 ? InvalidActorID : random() % 100;
        body.wheels = { unit(random), unit(random), unit(random), unit(random) };
        body.leader = random() % 120;
        body.local = static_cast<u16>(random());
        return body;
    }

    // The value each field reads back as, written with every field.
    Body RoundTrip(const Body& body, u32 fields = BodyFields::All)
    {
        const ComponentNetCodec& codec = GetCodec();

        std::vector<u8> bytes;
        ArchiveWriter writer(bytes);
        codec.write(writer, &body, fields, TestMap);
        writer.Finish();
        assert(!writer.IsError());

        Body read;
        ArchiveReader reader(bytes);
        codec.read(reader, &read, fields, TestMap);
        assert(!reader.IsError());
        assert(reader.GetBitsRemaining() < 8);
        return read;
    }

    bool SameRotation(const Quaternion& a, const Quaternion& b)
    {
        return a.w == b.w && a.wi == b.wi && a.wj == b.wj && a.wk == b.wk;
    }

    // Compares the fields in the mask, which have to be the same in both bodies.
    void AssertFields(const Body& a, const Body& b, u32 fields)
    {
        using namespace BodyFields;

        if (fields & Position) assert(a.position.x == b.position.x && a.position.y == b.position.y && a.position.z == b.position.z);
        if (fields & Rotation) assert(SameRotation(a.rotation, b.rotation));
        if (fields & Speed) assert(a.speed == b.speed);
        if (fields & Lap) assert(a.lap == b.lap);
        if (fields & Visible) assert(a.visible == b.visible);
        if (fields & BodyFields::Mode) assert(a.mode == b.mode);
        if (fields & Target) assert(a.target == b.target);
        if (fields & Wheels) assert(a.wheels == b.wheels);
        if (fields & Leader) assert(a.leader == b.leader);
    }
}

static void TestRoundTrip()
{
    std::mt19937 random(51);

    for (u32 iteration = 0; iteration < 10000; ++iteration)
    {
        const Body body = RandomBody(random);
        const Body read = RoundTrip(body);

        assert(std::abs(read.position.x - body.position.x) <= 0.0051f);
        assert(std::abs(read.speed - body.speed) <= 0.051f);
        assert(read.lap == body.lap && read.visible == body.visible && read.mode == body.mode);
        assert(read.target == body.target);
        assert(read.leader == (body.leader < 100 ? body.leader : InvalidActorID));

        for (u32 wheel = 0; wheel < 4; ++wheel)
        {
            assert(std::abs(read.wheels[wheel] - body.wheels[wheel]) <= 0.0051f);
        }

        // A field that is not replicated keeps the value it had.
        assert(read.local == 0);

        // What was read once reads back the same. A rotation is normalized when it is read, so
        // it can move by a step when it is written again.
        const Body again = RoundTrip(read);
        AssertFields(again, read, BodyFields::All & ~BodyFields::Rotation);

        const float dot = std::abs(again.rotation.w * read.rotation.w + again.rotation.wi * read.rotation.wi + again.rotation.wj * read.rotation.wj + again.rotation.wk * read.rotation.wk);
        assert(dot > 0.99999f);
    }
}

static void TestFieldMasks()
{
    std::mt19937 random(53);

    for (u32 iteration = 0; iteration < 10000; ++iteration)
    {
        const u32 fields = random() & BodyFields::All;
        const Body source = RandomBody(random);
        const Body target = RandomBody(random);
        const Body quantized = RoundTrip(source);

        const ComponentNetCodec& codec = GetCodec();
        std::vector<u8> bytes;
        ArchiveWriter writer(bytes);
        codec.write(writer, &source, fields, TestMap);
        writer.Finish();

        Body read = target;
        ArchiveReader reader(bytes);
        codec.read(reader, &read, fields, TestMap);
        assert(!reader.IsError());

        AssertFields(read, quantized, fields);
        AssertFields(read, target, ~fields & BodyFields::All);
        assert(read.local == target.local);
    }

    // No fields write nothing.
    {
        const Body body;
        std::vector<u8> bytes;
        ArchiveWriter writer(bytes);
        GetCodec().write(writer, &body, 0, TestMap);
        assert(writer.GetBitsWritten() == 0);
    }
}

static void TestMaxBits()
{
    const ComponentNetCodec& codec = GetCodec();

    const u32 expected = GetMaxBits<Vector3>(BodyPosition)
        + GetMaxBits<Quaternion>(Encoding::UnitQuat{})
        + GetMaxBits<float>(BodySpeed)
        + GetMaxBits<u32>(Encoding::VarUInt{})
        + 1
        + 2
        + 33
        + GetMaxBits<std::array<float, 4>>(BodyWheel)
        + 33;

    assert(codec.max_bits == expected);
    assert(codec.field_count == 9);

    // No body writes more than it says it can.
    std::mt19937 random(57);

    for (u32 iteration = 0; iteration < 1000; ++iteration)
    {
        const Body body = RandomBody(random);
        std::vector<u8> bytes;
        ArchiveWriter writer(bytes);
        codec.write(writer, &body, BodyFields::All, TestMap);
        assert(writer.GetBitsWritten() <= codec.max_bits);
    }

    const ComponentNetCodec* tag = g_components<Tag>.storage.net;
    assert(tag != nullptr && tag->field_count == 0 && tag->max_bits == 0);
}

static void TestEnumAndArray()
{
    const ComponentNetCodec& codec = GetCodec();

    // An enum with names takes the width of its last index.
    Body body;
    body.mode = Mode::Run;

    std::vector<u8> bytes;
    {
        ArchiveWriter writer(bytes);
        codec.write(writer, &body, BodyFields::Mode, TestMap);
        assert(writer.GetBitsWritten() == 2);
    }

    // An index past the last name is malformed.
    {
        std::vector<u8> malformed;
        ArchiveWriter writer(malformed);
        writer.WriteBits(3, 2);
        writer.Finish();

        Body read;
        ArchiveReader reader(malformed);
        codec.read(reader, &read, BodyFields::Mode, TestMap);
        assert(reader.IsError());
    }

    // An encoding on an array applies to each element.
    {
        std::vector<u8> wheels;
        ArchiveWriter writer(wheels);
        codec.write(writer, &body, BodyFields::Wheels, TestMap);
        assert(writer.GetBitsWritten() == 4 * GetMaxBits<float>(BodyWheel));
    }
}

static void TestActorRefs()
{
    const ComponentNetCodec& codec = GetCodec();

    Body body;
    body.target = 7;
    body.leader = 500;

    // The map has no ID for 500, so it goes as none.
    const Body read = RoundTrip(body, BodyFields::Target | BodyFields::Leader);
    assert(read.target == 7);
    assert(read.leader == InvalidActorID);

    // An ID the map has no actor for reads back as none.
    {
        std::vector<u8> bytes;
        ArchiveWriter writer(bytes);
        writer.WriteBool(true);
        writer.WriteBits(2000, 12);
        writer.Finish();

        Body unknown;
        unknown.target = 3;
        ArchiveReader reader(bytes);
        codec.read(reader, &unknown, BodyFields::Target, TestMap);
        assert(!reader.IsError());
        assert(unknown.target == InvalidActorID);
    }

    // The references, without the ones that hold no actor.
    assert(codec.collect_refs != nullptr);

    std::array<ActorID, 4> actors = {};
    assert(codec.collect_refs(&body, actors.data(), static_cast<u32>(actors.size())) == 2);
    assert(actors[0] == 7 && actors[1] == 500);

    body.target = InvalidActorID;
    assert(codec.collect_refs(&body, actors.data(), static_cast<u32>(actors.size())) == 1);
    assert(actors[0] == 500);

    // The count is the whole count, past the capacity too.
    body.target = 9;
    assert(codec.collect_refs(&body, actors.data(), 1) == 2);
    assert(actors[0] == 9);

    assert(g_components<Tag>.storage.net->collect_refs == nullptr);
}

static void TestDetect()
{
    const ComponentNetCodec& codec = GetCodec();

    // From values on a step, so a small change cannot cross to the next one.
    Body body = RoundTrip(Body{ .position = Vector3(10.0f, 20.0f, 30.0f), .speed = 10.0f });
    Body shadow = body;

    assert(codec.detect(&body, &shadow) == 0);

    // Below the precision is no change.
    body.speed += 0.01f;
    body.position.x += 0.001f;
    assert(codec.detect(&body, &shadow) == 0);

    // Above it is, and the shadow takes the new value.
    body.speed += 1.0f;
    body.lap = 3;
    assert(codec.detect(&body, &shadow) == (BodyFields::Speed | BodyFields::Lap));
    assert(shadow.speed == body.speed && shadow.lap == 3);
    assert(codec.detect(&body, &shadow) == 0);

    // A field the codec does not send is never a change.
    body.local = 99;
    assert(codec.detect(&body, &shadow) == 0);

    // Steps below the precision add up, against the value last sent, until they cross one.
    {
        Body drifting = RoundTrip(Body{ .speed = 20.0f });
        Body sent = drifting;
        u32 changes = 0;

        for (u32 step = 0; step < 100; ++step)
        {
            drifting.speed += 0.01f;
            changes += codec.detect(&drifting, &sent) != 0 ? 1 : 0;
        }

        assert(changes >= 9 && changes <= 11);
        assert(std::abs(sent.speed - drifting.speed) <= 0.1f);
    }

    // The reference changes by its actor, and the array by any element.
    body.target = 4;
    assert(codec.detect(&body, &shadow) == BodyFields::Target);
    body.wheels[3] = 0.5f;
    assert(codec.detect(&body, &shadow) == BodyFields::Wheels);
}

static void TestHooksAndPolicies()
{
    const ComponentNetCodec& codec = GetCodec();
    assert(codec.policy == NetPolicy::SkipOwner);

    Body body;
    assert(codec.condition != nullptr);
    assert(!codec.condition(0, &body));
    body.visible = true;
    assert(codec.condition(0, &body));

    assert(codec.save_state != nullptr && codec.restore_state != nullptr);

    Body::simulation = 1234;
    std::vector<u8> bytes;
    {
        ArchiveWriter writer(bytes);
        codec.save_state(0, &body, writer);
    }

    Body::simulation = 0;
    ArchiveReader reader(bytes);
    codec.restore_state(0, &body, reader);
    assert(Body::simulation == 1234);

    const ComponentNetCodec& tag = *g_components<Tag>.storage.net;
    assert(tag.policy == NetPolicy::Always);
    assert(tag.condition == nullptr && tag.save_state == nullptr && tag.restore_state == nullptr);
}

static void TestReplicatedComponents()
{
    // Uses Plain, so its set is attached, and has no codec.
    assert(g_components<Plain>.storage.net == nullptr);

    const std::span<ComponentStorage* const> components = ECS::GetReplicatedComponents();
    assert(components.size() == 2);
    assert(std::is_sorted(components.begin(), components.end(), [](const ComponentStorage* a, const ComponentStorage* b) { return a->hash < b->hash; }));
    assert(std::find(components.begin(), components.end(), &g_components<Body>.storage) != components.end());
    assert(std::find(components.begin(), components.end(), &g_components<Tag>.storage) != components.end());

    // The same list each time.
    assert(ECS::GetReplicatedComponents().data() == components.data());
    assert(ECS::GetNetSchemaHash() == ECS::GetNetSchemaHash());
}

static void TestSchemaHash()
{
    const u64 probe = ECS::MakeNetCodec<Probe>().schema_hash;

    // Two components that say the same have the same hash.
    assert(ECS::MakeNetCodec<ProbeOther>().schema_hash == probe);

    assert(ECS::MakeNetCodec<ProbePrecision>().schema_hash != probe);
    assert(ECS::MakeNetCodec<ProbeName>().schema_hash != probe);
    assert(ECS::MakeNetCodec<ProbeOrder>().schema_hash != probe);
    assert(ECS::MakeNetCodec<ProbePolicy>().schema_hash != probe);

    // The value is pinned, so a change to how it is made, or a compiler that makes it
    // differently, is seen here.
    assert(probe == 0xb80b0d40dc7065cbull);
}

static void TestCreateFromDecoded()
{
    ComponentStorage& storage = g_components<Body>.storage;

    Body source;
    source.speed = 12.5f;

    std::vector<u8> bytes;
    {
        ArchiveWriter writer(bytes);
        storage.net->write(writer, &source, BodyFields::All, TestMap);
    }

    // Decoded into a copy of the initial value, then added, so OnCreate sees what was sent.
    Body decoded = *reinterpret_cast<const Body*>(storage.initial);
    ArchiveReader reader(bytes);
    storage.net->read(reader, &decoded, BodyFields::All, TestMap);
    assert(!reader.IsError());

    const ActorID actor = ECS::AddActor();
    Body::created_speed = -1.0f;
    storage.Add(actor, &decoded);
    assert(Body::created_speed == 12.5f);

    ECS::RemoveActor(actor);
}

namespace
{
    // A component between guard bytes, which reading it must never change.
    struct GuardedBody
    {
        static constexpr u8 Guard = 0xCD;

        std::array<u8, 64> before;
        Body body;
        std::array<u8, 64> after;

        explicit GuardedBody(const Body& value)
            : body(value)
        {
            before.fill(Guard);
            after.fill(Guard);
        }

        bool AreGuardsIntact() const
        {
            return std::all_of(before.begin(), before.end(), [](u8 byte) { return byte == Guard; })
                && std::all_of(after.begin(), after.end(), [](u8 byte) { return byte == Guard; });
        }
    };

    // What any read leaves in a body: every value is one the encodings can produce.
    void AssertReadable(const Body& body)
    {
        assert(std::abs(body.position.x) <= 100.0f && std::abs(body.position.y) <= 100.0f && std::abs(body.position.z) <= 100.0f);
        assert(std::isfinite(body.rotation.Magnitude()));
        assert(body.speed >= 0.0f && body.speed <= 50.0f);
        assert(static_cast<u8>(body.mode) <= 2);
        assert(body.target == InvalidActorID || body.target < 100);
        assert(body.leader == InvalidActorID || body.leader < 100);

        for (float wheel : body.wheels)
        {
            assert(wheel >= -1.0f && wheel <= 1.0f);
        }
    }
}

// Every cut of a written body, and random payloads, read into a body between guards.
static void TestMalformedPayloads()
{
    const ComponentNetCodec& codec = GetCodec();
    std::mt19937 random(59);

    for (u32 iteration = 0; iteration < 200; ++iteration)
    {
        const u32 fields = (random() & BodyFields::All) | BodyFields::Leader;
        Body source = RandomBody(random);
        source.leader = random() % 100;

        std::vector<u8> bytes;
        ArchiveWriter writer(bytes);
        codec.write(writer, &source, fields, TestMap);
        writer.Finish();

        for (size_t length = 0; length < bytes.size(); ++length)
        {
            GuardedBody guarded(RoundTrip(RandomBody(random)));
            ArchiveReader reader(std::span<const u8>(bytes).first(length));
            codec.read(reader, &guarded.body, fields, TestMap);

            assert(reader.IsError());
            assert(guarded.AreGuardsIntact());
            AssertReadable(guarded.body);
        }
    }

    u32 failed = 0;

    for (u32 iteration = 0; iteration < 100000; ++iteration)
    {
        std::vector<u8> bytes(random() % 200);
        for (u8& byte : bytes)
        {
            byte = static_cast<u8>(random() % 3 == 0 ? random() : random() % 4);
        }

        const Body before = RoundTrip(RandomBody(random));
        GuardedBody guarded(before);
        ArchiveReader reader(bytes);
        codec.read(reader, &guarded.body, random() & BodyFields::All, TestMap);

        assert(guarded.AreGuardsIntact());
        assert(guarded.body.local == before.local);
        AssertReadable(guarded.body);
        failed += reader.IsError() ? 1 : 0;
    }

    assert(failed > 0 && failed < 100000);
    std::printf("Codec fuzz: %u of 100000 payloads failed\n", failed);
}

int main()
{
    TestRoundTrip();
    TestFieldMasks();
    TestMaxBits();
    TestEnumAndArray();
    TestActorRefs();
    TestDetect();
    TestHooksAndPolicies();
    TestReplicatedComponents();
    TestSchemaHash();
    TestCreateFromDecoded();
    TestMalformedPayloads();

    std::printf("All ECS net tests passed\n");
    return 0;
}
