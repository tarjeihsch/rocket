// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <algorithm>
#include <array>
#include <assert.h>
#include <cmath>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include <CVar.h>
#include <ECS.h>
#include <ECSUtils.h>
#include <Module.h>
#include <Stats.h>
#include <TickScheduler.h>

// A component with hooks, which count their calls so the test sees when they are made.
struct Counter
{
    int value;

    inline static int created = 0;
    inline static int destroyed = 0;
};

template<> struct ComponentMetadata<Counter>
{
    static constexpr std::string_view ComponentName = "counter";

    static void OnCreate(ActorID, Counter&) { ++Counter::created; }
    static void OnDestroy(ActorID, Counter&) { ++Counter::destroyed; }
};

// A component in level images, with nothing else to say.
struct Position
{
    float x;
    float y;
};

template<> struct ComponentMetadata<Position>
{
    static constexpr std::string_view ComponentName = "position";
};

// A component that says nothing: it is held in the same way, and stays out of level images.
struct Health
{
    float health;
};

// A component whose set holds two.
struct Pair
{
    int value;
};

template<> struct ComponentMetadata<Pair>
{
    static constexpr std::string_view ComponentName = "pair";
    static constexpr u32 Capacity = 2;
};

enum class Mode : u8
{
    Off,
    On,
};

template<> struct ECSEnum<Mode>
{
    static constexpr std::array names = { std::string_view("off"), std::string_view("on") };
};

// A component with members, one of them an enum that has names. It has no padding, so the
// bytes of two worlds that hold the same values are the same.
struct Dial
{
    Mode mode = Mode::On;
    u8 reserved[3] = {};
    float value = 0.5f;
    std::array<float, 2> range = { 0.25f, 0.75f };
};

template<> struct ComponentMetadata<Dial>
{
    static constexpr std::string_view ComponentName = "dial";
    static constexpr auto members = std::tuple{
        ComponentField{ "mode", &Dial::mode },
        ComponentField{ "value", &Dial::value },
        ComponentField{ "range", &Dial::range } };
};

// A component without data.
struct Marker
{
};

template<> struct ComponentMetadata<Marker>
{
    static constexpr std::string_view ComponentName = "marker";
};

static void CheckActors()
{
    ECS::Clear();

    const ActorID a = ECS::AddActor();
    const ActorID b = ECS::AddActor();
    assert(a == 0 && b == 1);
    assert(ECS::IsValidActor(a) && ECS::GetActorCount() == 2);
    assert(!ECS::IsValidActor(2) && !ECS::IsValidActor(InvalidActorID));

    // The ID of a removed actor goes to the next one.
    ECS::RemoveActor(a);
    assert(!ECS::IsValidActor(a) && ECS::GetActorCount() == 1);
    assert(ECS::AddActor() == a);

    // An actor that is not live is left as it is.
    ECS::RemoveActor(InvalidActorID);
    ECS::RemoveActor(2);
    assert(ECS::GetActorCount() == 2);

    for (u32 actor = 2; actor < MAX_ACTORS; ++actor)
    {
        assert(ECS::AddActor() == actor);
    }

    assert(ECS::AddActor() == InvalidActorID);
    assert(ECS::GetActorCount() == MAX_ACTORS);

    ECS::Clear();
    assert(ECS::GetActorCount() == 0 && !ECS::IsValidActor(0));
}

static void CheckComponents()
{
    ECS::Clear();

    const ActorID a = ECS::AddActor();
    const ActorID b = ECS::AddActor();

    ECS::AddComponent<Position>(a, { 1.0f, 2.0f });
    ECS::AddComponent<Health>(a, { 5.0f });

    assert(ECS::GetComponent<Position>(a).y == 2.0f);
    assert(ECS::FindComponent<Health>(a)->health == 5.0f);
    assert(ECS::FindComponent<Position>(b) == nullptr);
    assert(ECS::FindComponent<Position>(InvalidActorID) == nullptr);

    // A component given no value has the default.
    ECS::AddComponent<Position>(b);
    assert(ECS::GetComponent<Position>(b).x == 0.0f);

    u32 visited = 0;

    ECS::ForEach<Position, Health>([&](ActorID actor, Position& position, Health& health)
    {
        ++visited;
        assert(actor == a && position.x == 1.0f && health.health == 5.0f);
    });

    assert(visited == 1);

    // Removing a component moves the last one into its place, and loses nothing.
    ECS::Clear();

    ActorID actors[4];

    for (u32 index = 0; index < 4; ++index)
    {
        actors[index] = ECS::AddActor();
        ECS::AddComponent<Position>(actors[index], { static_cast<float>(index), 0.0f });
    }

    ECS::RemoveComponent<Position>(actors[0]);
    assert(ECS::FindComponent<Position>(actors[0]) == nullptr);

    visited = 0;

    ECS::ForEach<Position>([&](ActorID actor, Position& position)
    {
        ++visited;
        assert(position.x == static_cast<float>(actor));
    });

    assert(visited == 3);

    // Removing an actor takes its components of every kind, those that are not in level
    // images as well.
    ECS::AddComponent<Health>(actors[1], { 2.0f });
    ECS::RemoveActor(actors[1]);
    assert(ECS::FindComponent<Position>(actors[1]) == nullptr && ECS::FindComponent<Health>(actors[1]) == nullptr);

    // A set that is full takes no more.
    ECS::Clear();

    const Pair value = {};
    ComponentStorage& pairs = g_components<Pair>.storage;
    assert(pairs.Add(ECS::AddActor(), &value) != nullptr);
    assert(pairs.Add(ECS::AddActor(), &value) != nullptr);
    assert(pairs.Add(ECS::AddActor(), &value) == nullptr);
}

static void CheckHooks()
{
    ECS::Clear();
    Counter::created = 0;
    Counter::destroyed = 0;

    const ActorID a = ECS::AddActor();
    ECS::AddComponent<Counter>(a, { 7 });
    assert(Counter::created == 1 && Counter::destroyed == 0);

    ECS::RemoveComponent<Counter>(a);
    assert(Counter::destroyed == 1);

    ECS::AddComponent<Counter>(a);
    ECS::RemoveActor(a);
    assert(Counter::created == 2 && Counter::destroyed == 2);

    ECS::AddComponent<Counter>(ECS::AddActor());
    ECS::Clear();
    assert(Counter::created == 3 && Counter::destroyed == 3);
}

static void CheckSerialize()
{
    ECS::Clear();

    const ActorID a = ECS::AddActor();
    const ActorID b = ECS::AddActor();
    const ActorID c = ECS::AddActor();

    ECS::AddComponent<Position>(a, { 1.0f, 2.0f });
    ECS::AddComponent<Position>(c, { 3.0f, 4.0f });
    ECS::AddComponent<Counter>(b, { 9 });
    ECS::AddComponent<Health>(a, { 5.0f });

    std::vector<u8> image;
    ArchiveWriter writer(image);
    ECS::Serialize(writer);
    assert(!writer.IsError());
    writer.Finish();

    // Something else is in the ECS when the image is loaded, which goes.
    ECS::Clear();
    ECS::AddComponent<Health>(ECS::AddActor(), { 1.0f });
    Counter::created = 0;

    ArchiveReader reader(image);
    ECS::Serialize(reader);
    assert(!reader.IsError());

    assert(ECS::GetActorCount() == 3);
    assert(ECS::GetComponent<Position>(a).y == 2.0f && ECS::GetComponent<Position>(c).x == 3.0f);
    assert(ECS::GetComponent<Counter>(b).value == 9);
    assert(ECS::FindComponent<Position>(b) == nullptr);

    // A component that is not in level images is not in them, and the load took it away.
    assert(ECS::FindComponent<Health>(a) == nullptr);

    // The hooks of what it loaded were called, once all of it was in.
    assert(Counter::created == 1);

    // The components work as they did, after a load.
    ECS::RemoveComponent<Position>(a);
    assert(ECS::GetComponent<Position>(c).x == 3.0f);

    // An image that is cut short is refused.
    ArchiveReader truncated(std::span<const u8>(image.data(), 8));
    ECS::Serialize(truncated);
    assert(truncated.IsError());
}

static const ComponentSchema& FindSchema(const Schema& schema, std::string_view name)
{
    const auto found = std::ranges::find(schema.components, name, &ComponentSchema::name);
    assert(found != schema.components.end());

    return *found;
}

static void CheckSchema()
{
    const Schema schema = ECS::BuildSchema();
    assert(schema.max_actors == MAX_ACTORS);

    // Only the components that have a name are there, by name.
    assert(schema.components.size() == 5);
    assert(std::ranges::is_sorted(schema.components, {}, &ComponentSchema::name));

    const ComponentSchema& position = FindSchema(schema, "position");
    assert(position.hash == HashName("position") && position.stride == sizeof(Position));
    assert(position.capacity == DEFAULT_COMPONENT_CAPACITY && position.fields.empty());
    assert(position.initial == std::vector<u8>(sizeof(Position), 0));

    assert(FindSchema(schema, "pair").capacity == 2);

    const ComponentSchema& marker = FindSchema(schema, "marker");
    assert(marker.stride == 0 && marker.initial.empty() && marker.fields.empty());

    const ComponentSchema& dial = FindSchema(schema, "dial");
    assert(dial.stride == sizeof(Dial) && dial.initial.size() == sizeof(Dial) && dial.fields.size() == 3);
    assert(dial.fields[0].name == "mode" && dial.fields[0].type == "uint8_t" && dial.fields[0].offset == offsetof(Dial, mode));
    assert((dial.fields[0].enumerators == std::vector<std::string>{ "off", "on" }));
    assert(dial.fields[1].name == "value" && dial.fields[1].type == "float" && dial.fields[1].offset == offsetof(Dial, value));
    assert(dial.fields[1].enumerators.empty() && dial.fields[1].count == 0);

    // An array is its element's type and the number of them.
    assert(dial.fields[2].name == "range" && dial.fields[2].type == "float" && dial.fields[2].offset == offsetof(Dial, range) && dial.fields[2].count == 2);

    float initial_value;
    std::memcpy(&initial_value, dial.initial.data() + offsetof(Dial, value), sizeof(float));
    assert(dial.initial[offsetof(Dial, mode)] == static_cast<u8>(Mode::On) && initial_value == 0.5f);

    std::vector<u8> bytes;
    ArchiveWriter writer(bytes);
    Schema saved = schema;
    writer << saved;
    assert(!writer.IsError());
    writer.Finish();

    Schema loaded;
    ArchiveReader reader(bytes);
    reader >> loaded;
    assert(!reader.IsError());
    assert(loaded.max_actors == schema.max_actors && loaded.components.size() == schema.components.size());

    const ComponentSchema& loaded_dial = FindSchema(loaded, "dial");
    assert(loaded_dial.hash == dial.hash && loaded_dial.initial == dial.initial);
    assert(loaded_dial.fields[0].enumerators == dial.fields[0].enumerators && loaded_dial.fields[1].offset == dial.fields[1].offset);
    assert(loaded_dial.fields[2].count == 2 && loaded_dial.fields[1].count == 0);

    std::vector<u8> foreign = bytes;
    foreign[0] ^= 1;
    Schema refused;
    ArchiveReader foreign_reader(foreign);
    foreign_reader >> refused;
    assert(foreign_reader.IsError());
}

// The C bridge names a component by its index, and the value of an enum member by the value.
static void CheckNames()
{
    const uint32_t dial = ECS_FindComponent("dial");

    assert(std::string_view(ECS_GetComponentName(dial)) == "dial");
    assert(ECS_GetComponentName(MAX_COMPONENTS) == nullptr);

    assert(std::string_view(ECS_GetEnumerator(dial, 0, static_cast<u64>(Mode::On))) == "on");
    assert(ECS_GetEnumerator(dial, 0, 2) == nullptr);
    assert(ECS_GetEnumerator(dial, 1, 0) == nullptr);
    assert(ECS_GetEnumerator(dial, 2, 0) == nullptr);
}

static void CheckImage()
{
    ECS::Clear();

    const ActorID a = ECS::AddActor();
    const ActorID b = ECS::AddActor();
    const ActorID c = ECS::AddActor();

    ECS::AddComponent<Position>(a, { 1.0f, 2.0f });
    ECS::AddComponent<Position>(c, { 3.0f, 4.0f });
    ECS::AddComponent<Counter>(b, { 9 });
    ECS::AddComponent<Dial>(c, { Mode::Off, {}, 2.0f });
    ECS::AddComponent<Marker>(b);
    ECS::AddComponent<Health>(a, { 5.0f });

    std::vector<u8> saved;
    ArchiveWriter saver(saved);
    ECS::Serialize(saver);
    assert(!saver.IsError());
    saver.Finish();

    const Schema schema = ECS::BuildSchema();

    const Position positions[] = { { 1.0f, 2.0f }, { 3.0f, 4.0f } };
    const ActorID position_actors[] = { a, c };
    const Counter counters[] = { { 9 } };
    const ActorID counter_actors[] = { b };
    const Dial dials[] = { { Mode::Off, {}, 2.0f } };
    const ActorID dial_actors[] = { c };
    const ActorID marker_actors[] = { b };

    std::vector<ECS::ImageComponent> components;

    for (const ComponentSchema& component : schema.components)
    {
        ECS::ImageComponent image{ component.hash, component.stride };

        if (component.name == "position")
        {
            image.actors = position_actors;
            image.data = std::as_bytes(std::span(positions));
        }
        else if (component.name == "counter")
        {
            image.actors = counter_actors;
            image.data = std::as_bytes(std::span(counters));
        }
        else if (component.name == "dial")
        {
            image.actors = dial_actors;
            image.data = std::as_bytes(std::span(dials));
        }
        else if (component.name == "marker")
        {
            image.actors = marker_actors;
        }

        components.push_back(image);
    }

    std::vector<u8> written;
    ArchiveWriter writer(written);
    assert(ECS::WriteImage(writer, schema.max_actors, 3, components));
    writer.Finish();
    assert(written == saved);

    // The image loads, and is the world it was written from.
    ECS::Clear();

    ArchiveReader reader(written);
    ECS::Serialize(reader);
    assert(!reader.IsError());
    assert(ECS::GetActorCount() == 3);
    assert(ECS::GetComponent<Dial>(c).value == 2.0f && ECS::GetComponent<Dial>(c).mode == Mode::Off);
    assert(ECS::GetComponent<Counter>(b).value == 9 && ECS::FindComponent<Marker>(b) != nullptr);

    std::vector<u8> sink;
    ArchiveWriter refused(sink);

    assert(!ECS::WriteImage(refused, 2, 3, {}));

    std::vector<ECS::ImageComponent> bad = components;
    const auto position = std::ranges::find(bad, HashName("position"), &ECS::ImageComponent::hash);
    position->data = position->data.first(sizeof(Position));
    assert(!ECS::WriteImage(refused, schema.max_actors, 3, bad));

    const ActorID past[] = { a, 3 };
    position->data = std::as_bytes(std::span(positions));
    position->actors = past;
    assert(!ECS::WriteImage(refused, schema.max_actors, 3, bad));

    assert(sink.empty());
}

static void CheckWorldStats()
{
    ECS::Clear();

    const ECS::WorldStats empty = ECS::GetWorldStats();
    assert(empty.actors == 0 && empty.actor_capacity == MAX_ACTORS);
    assert(empty.reserved_bytes > 0 && empty.reserved_bytes >= empty.used_bytes);

    // A component takes its bytes and the actor beside it, from what is reserved already.
    const ActorID a = ECS::AddActor();
    ECS::AddComponent<Position>(a);

    const ECS::WorldStats filled = ECS::GetWorldStats();
    assert(filled.actors == 1);
    assert(filled.reserved_bytes == empty.reserved_bytes);
    assert(filled.used_bytes == empty.used_bytes + sizeof(Position) + sizeof(ActorID));

    ECS::Clear();
    assert(ECS::GetWorldStats().used_bytes == empty.used_bytes);
}

#if STATS_ENABLED
static const StatBase& FindECSStat(const char* name)
{
    for (const StatBase* stat : Stats::GetStats())
    {
        if (std::strcmp(stat->GetGroup().GetDisplayName(), "ECS") == 0 && std::strcmp(stat->GetName(), name) == 0)
        {
            return *stat;
        }
    }

    assert(false);
    return *Stats::GetStats()[0];
}

static void CheckStats()
{
    ECS::Clear();
    Module::GetModule("ECSModule")->Init();

    const StatBase& actors = FindECSStat("Actors");
    const StatBase& capacity = FindECSStat("Actor capacity");
    const StatBase& usage = FindECSStat("Actor usage (%)");
    const StatBase& reserved = FindECSStat("World reserved (KB)");
    const StatBase& used = FindECSStat("World used (KB)");
    const StatBase& actors_added = FindECSStat("Actors added");
    const StatBase& actors_removed = FindECSStat("Actors removed");
    const StatBase& components_added = FindECSStat("Components added");
    const StatBase& components_removed = FindECSStat("Components removed");

    // A group that is off records nothing.
    ECS::AddComponent<Position>(ECS::AddActor());
    TickScheduler::Run(0.0f);
    assert(Stats::GetLast(actors) == 0.0 && Stats::GetLast(actors_added) == 0.0 && Stats::GetLast(components_added) == 0.0);
    ECS::Clear();

    // The group takes its variable at the end of a frame.
    assert(CVarBase::SetFromLine("stats_ECS true"));
    Stats::EndFrame();

    const ActorID a = ECS::AddActor();
    const ActorID b = ECS::AddActor();
    ECS::AddComponent<Position>(a);
    ECS::AddComponent<Health>(a);
    ECS::AddComponent<Health>(b);
    ECS::RemoveComponent<Health>(b);
    ECS::RemoveActor(b);

    // An actor that is not live is not counted as removed.
    ECS::RemoveActor(b);
    ECS::RemoveActor(InvalidActorID);

    TickScheduler::Run(0.0f);

    assert(Stats::GetLast(actors_added) == 2.0 && Stats::GetLast(actors_removed) == 1.0);
    assert(Stats::GetLast(components_added) == 3.0 && Stats::GetLast(components_removed) == 1.0);

    const ECS::WorldStats world = ECS::GetWorldStats();
    assert(Stats::GetLast(actors) == 1.0);
    assert(Stats::GetLast(capacity) == static_cast<double>(MAX_ACTORS));
    assert(std::abs(Stats::GetLast(usage) - 100.0 / MAX_ACTORS) < 1e-4);
    assert(std::abs(Stats::GetLast(reserved) - world.reserved_bytes / 1024.0) < 1e-2);
    assert(std::abs(Stats::GetLast(used) - world.used_bytes / 1024.0) < 1e-2);

    // The counts start again in the next frame, and the sizes are those of the world then.
    TickScheduler::Run(0.0f);
    assert(Stats::GetLast(actors_added) == 0.0 && Stats::GetLast(components_added) == 0.0);
    assert(Stats::GetLast(actors) == 1.0);
    assert(Stats::GetPeak(actors_added) == 2.0);

    assert(CVarBase::SetFromLine("stats_ECS false"));
    Stats::EndFrame();

    ECS::Clear();
    Module::GetModule("ECSModule")->Shutdown();
}
#endif

int main()
{
    CheckActors();
    CheckComponents();
    CheckHooks();
    CheckSerialize();
    CheckSchema();
    CheckNames();
    CheckImage();
    CheckWorldStats();

#if STATS_ENABLED
    CheckStats();
#endif

    return 0;
}
