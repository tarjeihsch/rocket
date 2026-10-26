#pragma once

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include <Archive.h>
#include <AssetTypes.h>
#include <BulkData.h>
#include <CoreTypes.h>
#include <Jobs/Task.h>
#include <World.hpp>

#include "VMMacros.h"

struct lua_State;

// An argument VM::Call passes to a script function. A string is viewed and not copied,
// so it only has to outlive the call. Lua has one kind of number, so numbers are doubles.
using VMValue = std::variant<bool, double, std::string_view>;

/**
 * A cooked script: the Lua source ScriptEncoder.py wraps in an asset. The VM compiles
 * it every time it runs it, and the asset stays as it was cooked.
 */
struct Script
{
    // 'SCRP' read as a little-endian u32: the header of a cooked script.
    static constexpr u32 AssetMagic = 0x50524353u;
    static constexpr u32 AssetVersion = 1;

    // The path of the source the script was cooked from, such as Scripts/Main.lua.
    // The errors of the script name it.
    std::string name;

    std::string source;

    friend Archive& operator<<(Archive& archive, Script& script)
    {
        archive << script.name << script.source;
        return archive;
    }

    // Compiles the source, which fails the load if it does not compile: a script that
    // is cooked again with an error keeps the version already loaded. A script the VM
    // ran is queued to run again with the new version.
    static Task<bool> OnLoaded(AssetId id, const Script& script, const BulkReader& bulk);
};

using ScriptHandle = AssetHandle<Script>;

// A freed block of the heap, which holds the link to the next one of its size class.
struct VMHeapBlock
{
    VMHeapBlock* next;
};

// The memory of the scripts. A block that fits the largest size class is carved from
// a chunk, and recycled through the free list of its class when it is freed. The
// first granule of a chunk links it to the chunk before it, so the heap can give them
// all back. The VM is for the main thread, so the heap takes no locks.
struct VMHeap
{
    std::array<VMHeapBlock*, VM_HEAP_MAX_BLOCK / VM_HEAP_GRANULARITY> free_blocks = {};

    void* chunks = nullptr;
    u8* cursor = nullptr;
    u8* end = nullptr;

    // The bytes the scripts hold, as they asked for them, and the most they held.
    size_t used = 0;
    size_t peak = 0;

    // Growing past it fails.
    size_t limit = VM_MEMORY_LIMIT;
};

// A script the VM ran, which it keeps loaded.
struct VMScript
{
    AssetRef<Script> asset;

    // The name require ran the script under, or empty when RunScript ran it.
    std::string module;
};

// What the bridge does with one component of a world. The registration of the component
// makes these where the types of the world and of the component are known, and they take
// the world as a void*, so worlds of any size are in one table. The bridge checks the
// arguments, so these are only called with a live actor, and add, get and remove with
// what they need to find: add with an actor that does not have the component, and
// get and remove with one that does.
struct VMComponent
{
    std::string name;
    size_t size;

    bool (*has)(void* world, ActorID actor);

    // Adds a default component and returns it, or returns nullptr when the set is full.
    void* (*add)(void* world, ActorID actor);

    void* (*get)(void* world, ActorID actor);
    void (*remove)(void* world, ActorID actor);

    // The actors that have the component.
    u32 (*count)(void* world);

    // Writes the actors that have the component, up to the capacity, and returns how
    // many it wrote.
    u32 (*actors)(void* world, ActorID* actors, u32 capacity);
};

// A world scripts can work on, by the name they pick it with.
struct VMWorld
{
    std::string name;
    void* world;

    ActorID (*add_actor)(void* world);
    void (*remove_actor)(void* world, ActorID actor);
    bool (*is_valid)(void* world, ActorID actor);
    u32 (*actor_count)(void* world);

    // The components scripts can use in the world. The index of a component here is
    // the number the bridge names it with.
    std::vector<VMComponent> components;
};

// The state of the VM. The VM functions run scripts against it. See VM.h.
struct VMContext
{
    lua_State* state = nullptr;

    // The worlds scripts can work on. The index of a world here is the number the
    // bridge names it with.
    std::vector<VMWorld> worlds;

    // The scripts the VM ran, by asset.
    std::unordered_map<AssetId, VMScript> scripts;

    // The scripts of the VM whose assets were loaded again, which run again in the
    // next frame.
    std::unordered_set<AssetId> reloads;

    // Set when the Update of the scripts raised an error, which stops it from raising
    // the same error every frame. A script that is run or loaded again clears it.
    bool update_failed = false;

    // The memory of the state, which is why it lives as long as the state.
    VMHeap heap;
};
