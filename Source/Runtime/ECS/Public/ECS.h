#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <tuple>

#include <AssetTypes.h>
#include <Assertion.h>
#include <Delegate.h>
#include <ECSTypes.h>

// Marks a function of the ecs module as exported from the program or library that holds
// it: a function of the C bridge, so that the FFI of a script finds it by name in ffi.C,
// or a function that a host of the game library calls.
#ifndef ECS_API
#if defined(_WIN32)
#define ECS_API __declspec(dllexport)
#else
#define ECS_API __attribute__((visibility("default")))
#endif
#endif

// The actors of the game and their components. An actor is an ID, and a component is a
// value of a type that the actor has at most one of. There is one of each in the program,
// and a component type exists once it is used: nothing is registered. What a type says of
// itself, in its ComponentMetadata, decides whether it is in level images and in scripts.
//
// Scripts work on them through globals, by the ComponentName of each component:
//
//     local Transform = Component("transform")
//
//     local actor = AddActor()
//     local transform = AddComponent(actor, Transform)
//     transform.location.x = 5
//
//     for actor, transform in Each(Transform) do ... end
//
// AddActor returns nil when there are no more actors. AddComponent and GetComponent
// return a pointer to the component, or nil, so a script writes the component by writing
// the fields of the pointer. The pointer is good until a component of that type is
// removed, or the ECS is cleared or loaded, so a script gets it where it uses it and does
// not keep it across frames. The ID of a removed actor is given to the next actor that is
// added. A component that is not named, or has no members, is not there to a script.
namespace ECS
{
    // Adds an actor, the lowest ID that is free, or returns InvalidActorID when there
    // are MAX_ACTORS of them.
    ActorID AddActor();

    // Takes the actor and its components away. An actor that is not live is left as it is.
    void RemoveActor(ActorID actor);

    bool IsValidActor(ActorID actor);
    u32 GetActorCount();

    // How full the world is, and the memory it holds. The memory is that of the sets of the
    // components and the bit for each actor, which is static: Reserved is what the program
    // always holds, and Used is the part of it the live actors and components fill, not
    // counting the table that finds a component by its actor, which is only ever reserved.
    struct WorldStats
    {
        u32 actors;
        u32 actor_capacity;
        u64 reserved_bytes;
        u64 used_bytes;
    };

    WorldStats GetWorldStats();

    // Takes every actor and component away.
    void Clear();

    // Writes the actors and the components that have a ComponentName as a level image, or
    // reads one in their place. A load clears first, and calls OnCreate of what it read once
    // all of it is in. It fails on an image of other components, or of other limits.
    void Serialize(ArchiveWriter& archive);
    void Serialize(ArchiveReader& archive);

    // The components that have a ComponentName, as the level compiler reads them, and that
    // description written to a file.
    Schema BuildSchema();
    ECS_API bool SaveSchema(const std::filesystem::path& path);

    // The components that have a net codec, in the order of their name hashes, which both ends
    // of a connection agree on: the index of a component here is its index on the wire.
    std::span<ComponentStorage* const> GetReplicatedComponents();

    // The schema hashes of the replicated components, in that order. Two programs whose hashes
    // differ cannot read each other's components.
    u64 GetNetSchemaHash();

    // Broadcast with the name of a level once it is spawned, and with the name of the level it
    // replaces, before the replacement spawns.
    extern MulticastDelegate<void(std::string_view)> OnLevelLoaded;
    extern MulticastDelegate<void(std::string_view)> OnLevelUnloaded;

    // The name of the level the ECS holds, or empty while it holds none.
    extern std::string CurrentLevel;

    // Spawns a loaded level in place of the one the ECS holds, and makes it the current level.
    // Returns false when the level is not loaded or its image is not a level.
    bool SpawnLevel(AssetId level);

    // The actor must be live, and must not have one already.
    template<typename T>
    T& AddComponent(ActorID actor, const T& component = {})
    {
        ComponentStorage& storage = g_components<T>.storage;

        ensure(!storage.Contains(actor));

        void* added = storage.Add(actor, &component);
        ensure(added != nullptr);

        return *static_cast<T*>(added);
    }

    // The actor must have one.
    template<typename T>
    void RemoveComponent(ActorID actor)
    {
        ensure(g_components<T>.storage.Remove(actor));
    }

    // The actor must have one.
    template<typename T>
    T& GetComponent(ActorID actor)
    {
        return *g_components<T>.Find(actor);
    }

    // The component of the actor, or nullptr.
    template<typename T>
    T* FindComponent(ActorID actor)
    {
        return g_components<T>.Find(actor);
    }

    // Calls the function with each actor that has all the components, and the components, in
    // the order of the first one. A function can change what it is called with, but removing
    // a component of the first type moves the one that was last.
    template<typename... Components, typename Func>
    void ForEach(Func&& func)
    {
        const ComponentStorage& first = g_components<std::tuple_element_t<0, std::tuple<Components...>>>.storage;

        for (u32 index = 0; index < first.count; ++index)
        {
            const ActorID actor = first.actors[index];

            if ((g_components<Components>.storage.Contains(actor) && ...))
            {
                func(actor, *g_components<Components>.Find(actor)...);
            }
        }
    }
}

// The C bridge of the ecs module, the functions the scripts call through ffi.C and the
// editor calls to show the world. They are defined in ECS.cpp, and a component that is
// not there is answered as Invalid.
extern "C"
{
    ECS_API uint32_t ECS_AddActor();
    ECS_API void ECS_RemoveActor(uint32_t actor);
    ECS_API bool ECS_IsValidActor(uint32_t actor);
    ECS_API uint32_t ECS_GetActorCount();

    // Writes the live actors, lowest ID first, up to the capacity of the array, and
    // answers how many it wrote.
    ECS_API uint32_t ECS_GetActors(uint32_t* actors, uint32_t capacity);

    // Spawns a loaded level, as ECS::SpawnLevel does.
    ECS_API bool ECS_SpawnLevel(uint64_t level);

    // The name of the current level, or empty while there is none. It is valid until
    // another level is spawned.
    ECS_API const char* ECS_GetCurrentLevel();

    ECS_API uint32_t ECS_FindComponent(const char* name);

    // The ComponentName of the component at the index, or null for an index that names none,
    // so the component types are listed by their indices below MAX_COMPONENTS.
    ECS_API const char* ECS_GetComponentName(uint32_t component);

    ECS_API uint32_t ECS_GetComponentSize(uint32_t component);

    // The count is the number of elements of an array member, which has the type of its
    // element, and 0 for a member of one value.
    ECS_API bool ECS_GetField(uint32_t component, uint32_t index, const char** name, const char** type, uint32_t* offset, uint32_t* count);

    // The name of the value of an enum member, by the index of the member as ECS_GetField
    // gives it, or null when the member has no name for the value.
    ECS_API const char* ECS_GetEnumerator(uint32_t component, uint32_t field, uint64_t value);
    ECS_API void* ECS_AddComponent(uint32_t actor, uint32_t component);
    ECS_API void* ECS_GetComponent(uint32_t actor, uint32_t component);
    ECS_API bool ECS_HasComponent(uint32_t actor, uint32_t component);
    ECS_API bool ECS_RemoveComponent(uint32_t actor, uint32_t component);
    ECS_API uint32_t ECS_GetComponentCount(uint32_t component);
    ECS_API uint32_t ECS_GetComponentActors(uint32_t component, uint32_t* actors, uint32_t capacity);
}
