#include "ECS.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <span>
#include <string_view>
#include <utility>

#include <Asset.h>
#include <Math/MathTypes.h>
#include <Module.h>
#include <Stats.h>
#include <TickScheduler.h>
#include <Utils/File.h>

#include "ECSGlobals.h"

// How many actors and components there are, and what they take, are read once a frame. How
// many were added and removed is recorded where it happens, by the calls to add and remove:
// loading a level or clearing the world sets or drops them in bulk, and is not counted.
DECLARE_STAT_GROUP(ECS, "ECS");
DECLARE_COUNTER_STAT(Actors, "Actors", ECS);
DECLARE_COUNTER_STAT(ActorCapacity, "Actor capacity", ECS);
DECLARE_FLOAT_STAT(ActorUsage, "Actor usage (%)", ECS);
DECLARE_FLOAT_STAT(WorldReserved, "World reserved (KB)", ECS);
DECLARE_FLOAT_STAT(WorldUsed, "World used (KB)", ECS);
DECLARE_COUNTER_STAT(ActorsAdded, "Actors added", ECS);
DECLARE_COUNTER_STAT(ActorsRemoved, "Actors removed", ECS);
DECLARE_COUNTER_STAT(ComponentsAdded, "Components added", ECS);
DECLARE_COUNTER_STAT(ComponentsRemoved, "Components removed", ECS);

// The answer of the bridge to a component that is not there.
static constexpr uint32_t InvalidIndex = 0xFFFFFFFFu;

void* ComponentStorage::Add(ActorID actor, const void* value)
{
    if (count == capacity)
    {
        return nullptr;
    }

    std::byte* component = dense + count * stride;

    sparse[actor] = count;
    actors[count] = actor;
    ++count;

    std::memcpy(component, value, stride);

    ADD_COUNTER_STAT(ComponentsAdded, 1);

    if (on_create != nullptr)
    {
        on_create(actor, component);
    }

    return component;
}

bool ComponentStorage::Remove(ActorID actor)
{
    if (!Contains(actor))
    {
        return false;
    }

    const u32 index = sparse[actor];
    std::byte* component = dense + index * stride;

    if (on_destroy != nullptr)
    {
        on_destroy(actor, component);
    }

    // The last component takes the place of the one that went.
    const u32 last = --count;

    if (index != last)
    {
        std::memcpy(component, dense + last * stride, stride);
        actors[index] = actors[last];
        sparse[actors[index]] = index;
    }

    ADD_COUNTER_STAT(ComponentsRemoved, 1);

    return true;
}

void ComponentStorage::Clear()
{
    if (on_destroy != nullptr)
    {
        for (u32 index = 0; index < count; ++index)
        {
            on_destroy(actors[index], dense + index * stride);
        }
    }

    count = 0;
}

namespace ECS
{
    void Attach(ComponentStorage& storage)
    {
        ensure(g_ecs_component_count < MAX_COMPONENTS);

        g_ecs_components[g_ecs_component_count++] = &storage;
    }

    ActorID AddActor()
    {
        for (u32 word = 0; word < std::size(g_ecs_actors); ++word)
        {
            if (g_ecs_actors[word] == ~0ull)
            {
                continue;
            }

            const ActorID actor = word * 64 + std::countr_one(g_ecs_actors[word]);

            if (actor >= MAX_ACTORS)
            {
                break;
            }

            g_ecs_actors[word] |= 1ull << (actor % 64);
            ADD_COUNTER_STAT(ActorsAdded, 1);
            return actor;
        }

        return InvalidActorID;
    }

    void RemoveActor(ActorID actor)
    {
        if (!IsValidActor(actor))
        {
            return;
        }

        for (u32 index = 0; index < g_ecs_component_count; ++index)
        {
            g_ecs_components[index]->Remove(actor);
        }

        g_ecs_actors[actor / 64] &= ~(1ull << (actor % 64));
        ADD_COUNTER_STAT(ActorsRemoved, 1);
    }

    bool IsValidActor(ActorID actor)
    {
        return actor < MAX_ACTORS && (g_ecs_actors[actor / 64] >> (actor % 64) & 1) != 0;
    }

    u32 GetActorCount()
    {
        u32 actor_count = 0;

        for (const u64 word : g_ecs_actors)
        {
            actor_count += std::popcount(word);
        }

        return actor_count;
    }

    WorldStats GetWorldStats()
    {
        WorldStats stats{};
        stats.actors = GetActorCount();
        stats.actor_capacity = MAX_ACTORS;
        stats.reserved_bytes = sizeof(g_ecs_actors);
        stats.used_bytes = sizeof(g_ecs_actors);

        // The layout of a ComponentSet: the components, the actor of each, and the position
        // of every actor that might have one.
        for (u32 index = 0; index < g_ecs_component_count; ++index)
        {
            const ComponentStorage& storage = *g_ecs_components[index];

            stats.reserved_bytes += static_cast<u64>(storage.capacity) * (storage.stride + sizeof(ActorID)) + MAX_ACTORS * sizeof(u32);
            stats.used_bytes += static_cast<u64>(storage.count) * (storage.stride + sizeof(ActorID));
        }

        return stats;
    }

    void Clear()
    {
        for (u32 index = 0; index < g_ecs_component_count; ++index)
        {
            g_ecs_components[index]->Clear();
        }

        std::memset(g_ecs_actors, 0, sizeof(g_ecs_actors));
    }

    template<typename A>
    static void SerializeImage(A& archive)
    {
        u32 magic = ImageMagic;
        u32 version = ImageVersion;
        archive.Serialize(magic);
        archive.Serialize(version);

        if (magic != ImageMagic || version != ImageVersion)
        {
            archive.SetError();
            return;
        }

        // The components of the image, in the order of their names.
        std::array<ComponentStorage*, MAX_COMPONENTS> named;
        u32 named_count = 0;

        for (u32 index = 0; index < g_ecs_component_count; ++index)
        {
            if (!g_ecs_components[index]->name.empty())
            {
                named[named_count++] = g_ecs_components[index];
            }
        }

        std::sort(named.begin(), named.begin() + named_count, [](const ComponentStorage* a, const ComponentStorage* b) { return a->hash < b->hash; });

        u32 stored_count = named_count;
        archive.Serialize(stored_count);

        if (stored_count != named_count)
        {
            archive.SetError();
            return;
        }

        // Components release what they own before they are overwritten.
        if constexpr (IsLoading<A>)
        {
            Clear();
        }

        archive.SerializeBytes(g_ecs_actors, sizeof(g_ecs_actors));

        const std::span<ComponentStorage*> components(named.data(), named_count);

        for (ComponentStorage* storage : components)
        {
            u64 hash = storage->hash;
            u32 count = storage->count;
            archive.Serialize(hash);
            archive.Serialize(count);

            if (hash != storage->hash || count > storage->capacity)
            {
                archive.SetError();
                return;
            }

            archive.SerializeBytes(storage->actors, count * sizeof(ActorID));
            archive.SerializeBytes(storage->dense, count * storage->stride);

            if constexpr (!IsLoading<A>)
            {
                continue;
            }

            storage->count = count;

            for (u32 index = 0; index < count; ++index)
            {
                if (storage->actors[index] >= MAX_ACTORS)
                {
                    archive.SetError();
                    return;
                }

                storage->sparse[storage->actors[index]] = index;
            }
        }

        if (!IsLoading<A> || archive.IsError())
        {
            return;
        }

        // The components are all in, so a hook finds the others of its actor.
        for (ComponentStorage* storage : components)
        {
            if (storage->on_create == nullptr)
            {
                continue;
            }

            for (u32 index = 0; index < storage->count; ++index)
            {
                storage->on_create(storage->actors[index], storage->dense + index * storage->stride);
            }
        }
    }

    void Serialize(ArchiveWriter& archive)
    {
        SerializeImage(archive);
    }

    void Serialize(ArchiveReader& archive)
    {
        SerializeImage(archive);
    }
}

// The set of a component a script names by its index, or nullptr. Only those with a
// ComponentName are there to a script, with or without members.
static ComponentStorage* GetScriptStorage(uint32_t component)
{
    return component < g_ecs_component_count && !g_ecs_components[component]->name.empty() ? g_ecs_components[component] : nullptr;
}

// The C bridge of the ecs module, declared in ECS.h.
extern "C"
{
ECS_API uint32_t ECS_AddActor()
{
    return ECS::AddActor();
}

ECS_API void ECS_RemoveActor(uint32_t actor)
{
    ECS::RemoveActor(actor);
}

ECS_API bool ECS_IsValidActor(uint32_t actor)
{
    return ECS::IsValidActor(actor);
}

ECS_API uint32_t ECS_GetActorCount()
{
    return ECS::GetActorCount();
}

ECS_API uint32_t ECS_GetActors(uint32_t* actors, uint32_t capacity)
{
    uint32_t written = 0;

    for (u32 word = 0; word < std::size(g_ecs_actors) && written < capacity; ++word)
    {
        // Each set bit is a live actor, and clearing the lowest one moves to the next.
        for (u64 bits = g_ecs_actors[word]; bits != 0 && written < capacity; bits &= bits - 1)
        {
            actors[written++] = word * 64 + std::countr_zero(bits);
        }
    }

    return written;
}

ECS_API bool ECS_SpawnLevel(uint64_t level)
{
    return ECS::SpawnLevel(level);
}

ECS_API const char* ECS_GetCurrentLevel()
{
    return ECS::CurrentLevel.c_str();
}

ECS_API uint32_t ECS_FindComponent(const char* name)
{
    for (uint32_t component = 0; component < g_ecs_component_count; ++component)
    {
        if (GetScriptStorage(component) != nullptr && g_ecs_components[component]->name == name)
        {
            return component;
        }
    }

    return InvalidIndex;
}

// The name is the string literal of the metadata.
ECS_API const char* ECS_GetComponentName(uint32_t component)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr ? storage->name.data() : nullptr;
}

ECS_API uint32_t ECS_GetComponentSize(uint32_t component)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr ? storage->stride : 0;
}

// Gives the member of a component at an index, or false past the last one. The names are
// the string literals of the metadata.
ECS_API bool ECS_GetField(uint32_t component, uint32_t index, const char** name, const char** type, uint32_t* offset, uint32_t* count)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    if (storage == nullptr || index >= storage->fields.size())
    {
        return false;
    }

    const ECSField& field = storage->fields[index];

    *name = field.name.data();
    *type = field.type.data();
    *offset = static_cast<uint32_t>(field.offset);
    *count = field.count;

    return true;
}

// An enum names its values by the index of each value, in the string literals of its ECSEnum.
ECS_API const char* ECS_GetEnumerator(uint32_t component, uint32_t field, uint64_t value)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    if (storage == nullptr || field >= storage->fields.size())
    {
        return nullptr;
    }

    const std::span<const std::string_view> enumerators = storage->fields[field].enumerators;

    return value < enumerators.size() ? enumerators[value].data() : nullptr;
}

// Adds a component with its default value, and answers null if the actor is not live, has
// one already, or the set of the component is full.
ECS_API void* ECS_AddComponent(uint32_t actor, uint32_t component)
{
    ComponentStorage* storage = GetScriptStorage(component);

    if (storage == nullptr || !ECS::IsValidActor(actor) || storage->Contains(actor))
    {
        return nullptr;
    }

    return storage->Add(actor, storage->initial);
}

ECS_API void* ECS_GetComponent(uint32_t actor, uint32_t component)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr ? storage->Get(actor) : nullptr;
}

ECS_API bool ECS_HasComponent(uint32_t actor, uint32_t component)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr && storage->Contains(actor);
}

ECS_API bool ECS_RemoveComponent(uint32_t actor, uint32_t component)
{
    ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr && storage->Remove(actor);
}

ECS_API uint32_t ECS_GetComponentCount(uint32_t component)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    return storage != nullptr ? storage->count : 0;
}

// Writes the actors that have the component, up to the capacity of the array, and answers
// how many it wrote.
ECS_API uint32_t ECS_GetComponentActors(uint32_t component, uint32_t* actors, uint32_t capacity)
{
    const ComponentStorage* storage = GetScriptStorage(component);

    if (storage == nullptr)
    {
        return 0;
    }

    const uint32_t written = Math::Min(storage->count, capacity);
    std::copy_n(storage->actors, written, actors);

    return written;
}
}

namespace ECS
{
    MulticastDelegate<void(std::string_view)> OnLevelLoaded;
    MulticastDelegate<void(std::string_view)> OnLevelUnloaded;

    std::string CurrentLevel;
}

bool ECS::SpawnLevel(AssetId id)
{
    const AssetRef<Level> level = AssetManager::Get().Get(AssetHandle<Level>{ id });

    if (!level.IsValid())
    {
        Log::Error("[ECS] Failed to spawn a level that is not loaded\n");
        return false;
    }

    // The level it replaces ends first, while its actors are still there.
    const std::string name(AssetManager::Get().GetName(id));

    if (!CurrentLevel.empty())
    {
        OnLevelUnloaded.Broadcast(CurrentLevel);
        CurrentLevel.clear();
    }

    ArchiveReader reader(level->image);
    Serialize(reader);

    if (reader.IsError())
    {
        Clear();
        Log::Error("Failed to spawn level %s\n", name.c_str());
        return false;
    }

    CurrentLevel = name;
    OnLevelLoaded.Broadcast(CurrentLevel);

    return true;
}

#if STATS_ENABLED
static void TickECSStats(float delta_time)
{
    if (!StatGroup_ECS.IsEnabled())
    {
        return;
    }

    const ECS::WorldStats world = ECS::GetWorldStats();

    ADD_COUNTER_STAT(Actors, static_cast<i32>(world.actors));
    ADD_COUNTER_STAT(ActorCapacity, static_cast<i32>(world.actor_capacity));
    SET_FLOAT_STAT(ActorUsage, 100.0f * static_cast<float>(world.actors) / static_cast<float>(world.actor_capacity));
    SET_FLOAT_STAT(WorldReserved, static_cast<float>(world.reserved_bytes) / 1024.0f);
    SET_FLOAT_STAT(WorldUsed, static_cast<float>(world.used_bytes) / 1024.0f);
}
#endif

// Registers the level asset, and clears the ECS as it shuts down. It runs after the asset
// module, which its levels are loaded by.
class ECSModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
        AssetManager::Get().RegisterAsset<Level>();

#if STATS_ENABLED
        TickScheduler::Register(TickScheduler::Stage::PostSimulation, 0, "ECSStats", TickECSStats);
#endif
    }

    void Shutdown() override
    {
#if STATS_ENABLED
        TickScheduler::Unregister("ECSStats");
#endif

        // The components release what they own before the asset manager shuts down.
        ECS::Clear();
    }
};

DECLARE_MODULE(ECSModule);

Schema ECS::BuildSchema()
{
    Schema schema;
    schema.max_actors = MAX_ACTORS;

    for (u32 index = 0; index < g_ecs_component_count; ++index)
    {
        const ComponentStorage& storage = *g_ecs_components[index];

        if (storage.name.empty())
        {
            continue;
        }

        ComponentSchema& component = schema.components.emplace_back();
        component.name = storage.name;
        component.hash = storage.hash;
        component.stride = storage.stride;
        component.capacity = storage.capacity;
        component.initial.assign(reinterpret_cast<const u8*>(storage.initial), reinterpret_cast<const u8*>(storage.initial) + storage.stride);

        for (const ECSField& field : storage.fields)
        {
            FieldSchema& described = component.fields.emplace_back();
            described.name = field.name;
            described.type = field.type;
            described.offset = static_cast<u32>(field.offset);
            described.enumerators.assign(field.enumerators.begin(), field.enumerators.end());
            described.count = field.count;
        }
    }

    std::ranges::sort(schema.components, {}, &ComponentSchema::name);

    return schema;
}

bool ECS::SaveSchema(const std::filesystem::path& path)
{
    Schema schema = BuildSchema();

    std::vector<u8> data;
    ArchiveWriter writer(data);
    writer << schema;
    writer.Finish();

    return SaveFileAtomic(path, data) != SaveResult::Failed;
}

std::span<ComponentStorage* const> ECS::GetReplicatedComponents()
{
    // Built on first use, once every set has attached itself.
    static const auto replicated = []
    {
        std::pair<std::array<ComponentStorage*, MAX_COMPONENTS>, u32> list{};

        for (u32 index = 0; index < g_ecs_component_count; ++index)
        {
            if (g_ecs_components[index]->net != nullptr)
            {
                list.first[list.second++] = g_ecs_components[index];
            }
        }

        std::sort(list.first.begin(), list.first.begin() + list.second, [](const ComponentStorage* a, const ComponentStorage* b) { return a->hash < b->hash; });
        return list;
    }();

    return { replicated.first.data(), replicated.second };
}

u64 ECS::GetNetSchemaHash()
{
    const std::span<ComponentStorage* const> components = GetReplicatedComponents();
    const u32 count = static_cast<u32>(components.size());
    u64 hash = HashBytes({ reinterpret_cast<const u8*>(&count), sizeof(count) });

    for (const ComponentStorage* storage : components)
    {
        hash = HashBytes({ reinterpret_cast<const u8*>(&storage->net->schema_hash), sizeof(u64) }, hash);
    }

    return hash;
}
