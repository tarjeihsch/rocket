#pragma once

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <Archive.h>
#include <CoreTypes.h>
#include <Hash.h>

#include "ComponentMetadata.h"
#include "ComponentNet.h"
#include "ECSMacros.h"

template<typename T>
concept ComponentHasOnCreate = requires(ActorID actor, T& component) { ComponentMetadata<T>::OnCreate(actor, component); };

template<typename T>
concept ComponentHasOnDestroy = requires(ActorID actor, T& component) { ComponentMetadata<T>::OnDestroy(actor, component); };

// The sparse set of one component type: the components packed in a row, the actor of each,
// and the position of each actor. Its operations are written once, for every type, so the
// type only describes itself. The memory is the ComponentSet of the type's.
struct ComponentStorage
{
    // The ComponentName of the type, or empty when it is not in level images.
    std::string_view name;
    u64 hash;

    // The members scripts see, or none when it is not in scripts.
    std::span<const ECSField> fields;

    u32 stride;
    u32 capacity;
    u32 count;

    std::byte* dense;
    ActorID* actors;
    u32* sparse;

    // The value of a new component that is given none.
    const std::byte* initial;

    void (*on_create)(ActorID actor, void* component);
    void (*on_destroy)(ActorID actor, void* component);

    // How the component goes over the network, or nullptr when it is not replicated.
    const ComponentNetCodec* net;

    bool Contains(ActorID actor) const
    {
        return actor < MAX_ACTORS && sparse[actor] < count && actors[sparse[actor]] == actor;
    }

    // The component of the actor, or nullptr.
    void* Get(ActorID actor) const
    {
        return Contains(actor) ? dense + sparse[actor] * stride : nullptr;
    }

    // Adds the actor with a copy of the value, and returns the component, or nullptr when
    // the set is full. The actor must not have one.
    void* Add(ActorID actor, const void* value);

    // Takes the component away, and returns whether the actor had one.
    bool Remove(ActorID actor);

    // Takes all the components away.
    void Clear();
};

namespace ECS
{
    // Adds the set to the table of the ones there are. Each set does it as the program starts.
    void Attach(ComponentStorage& storage);
}

template<typename T>
constexpr u32 GetComponentCapacity()
{
    if constexpr (requires { ComponentMetadata<T>::Capacity; })
    {
        return ComponentMetadata<T>::Capacity;
    }
    else
    {
        return DEFAULT_COMPONENT_CAPACITY;
    }
}

// The memory of the sparse set of T, and the storage that works on it. It exists once T is
// used anywhere, as g_components<T>, and attaches itself, so no one registers a component.
// The memory is static and never constructed, so a set costs nothing until it is used.
template<typename T>
struct ComponentSet
{
    // The components are moved as bytes, and a hook is what lets one own something.
    static_assert(std::is_trivially_copyable_v<T>);
    static_assert(ComponentNamed<T> || !ComponentScriptable<T>, "A component with members needs a ComponentName");

    static constexpr u32 Capacity = GetComponentCapacity<T>();

    ComponentStorage storage;

    alignas(T) std::byte dense[Capacity * sizeof(T)];
    ActorID actors[Capacity];
    u32 sparse[MAX_ACTORS];

    ComponentSet()
    {
        static const T initial{};

        storage =
        {
            // A type without data takes no bytes in the set, which is what the scripts see too.
            .stride = std::is_empty_v<T> ? 0 : sizeof(T),
            .capacity = Capacity,
            .dense = dense,
            .actors = actors,
            .sparse = sparse,
            .initial = reinterpret_cast<const std::byte*>(&initial),
        };

        if constexpr (ComponentNamed<T>)
        {
            storage.name = ComponentMetadata<T>::ComponentName;
            storage.hash = HashName(storage.name);
        }

        if constexpr (ComponentScriptable<T>)
        {
            static const std::vector<ECSField> fields = ECS::DescribeComponent<T>();
            storage.fields = fields;
        }

        if constexpr (ComponentHasOnCreate<T>)
        {
            storage.on_create = [](ActorID actor, void* component) { ComponentMetadata<T>::OnCreate(actor, *static_cast<T*>(component)); };
        }

        if constexpr (ComponentHasOnDestroy<T>)
        {
            storage.on_destroy = [](ActorID actor, void* component) { ComponentMetadata<T>::OnDestroy(actor, *static_cast<T*>(component)); };
        }

        if constexpr (ComponentReplicated<T>)
        {
            static const ComponentNetCodec codec = ECS::MakeNetCodec<T>();
            storage.net = &codec;
        }

        ECS::Attach(storage);
    }

    T* Find(ActorID actor)
    {
        return static_cast<T*>(storage.Get(actor));
    }
};

template<typename T>
inline ComponentSet<T> g_components;

/**
 * A cooked level: the image of the ECS that AssetCompiler::WriteLevel writes. Loading it keeps the
 * image; ECS::SpawnLevel copies the image into the components with ECS::Serialize, which
 * makes the level the current one.
 */
struct Level
{
    // 'LEVL' read as a little-endian u32: the header of a cooked level.
    static constexpr u32 AssetMagic = 0x4C56454Cu;
    static constexpr u32 AssetVersion = 4;
    static constexpr std::string_view AssetName = "Level";

    std::vector<u8> image;

    static void Serialize(auto& archive, auto& level)
    {
        archive.Serialize(level.image);
    }

    static u64 GetMemorySize(const Level& level)
    {
        return sizeof(Level) + level.image.size();
    }
};

namespace ECS
{
    // 'WRLD' read as a little-endian u32: the header of the ECS in a level image.
    inline constexpr u32 ImageMagic = 0x444C5257u;
    inline constexpr u32 ImageVersion = 2;

    struct ImageComponent
    {
        u64 hash = 0;
        u32 stride = 0;
        std::span<const ActorID> actors;
        std::span<const std::byte> data;
    };
}

struct FieldSchema
{
    std::string name;
    std::string type;
    u32 offset = 0;
    std::vector<std::string> enumerators;
    // The elements of an array, of the type, or 0 for one value.
    u32 count = 0;

    static void Serialize(auto& archive, auto& field)
    {
        archive.Serialize(field.name);
        archive.Serialize(field.type);
        archive.Serialize(field.offset);
        archive.Serialize(field.enumerators);
        archive.Serialize(field.count);
    }
};

struct ComponentSchema
{
    std::string name;
    u64 hash = 0;
    u32 stride = 0;
    u32 capacity = 0;
    std::vector<u8> initial;
    std::vector<FieldSchema> fields;

    static void Serialize(auto& archive, auto& component)
    {
        archive.Serialize(component.name);
        archive.Serialize(component.hash);
        archive.Serialize(component.stride);
        archive.Serialize(component.capacity);
        archive.Serialize(component.initial);
        archive.Serialize(component.fields);
    }
};

struct Schema
{
    static constexpr u32 Magic = 0x4D484353u;
    static constexpr u32 Version = 3;

    u32 max_actors = 0;
    std::vector<ComponentSchema> components;

    static void Serialize(auto& archive, auto& schema)
    {
        u32 magic = Magic;
        u32 version = Version;
        archive.Serialize(magic);
        archive.Serialize(version);

        if (archive.Check(magic == Magic && version == Version))
        {
            archive.Serialize(schema.max_actors);
            archive.Serialize(schema.components);
        }
    }
};
