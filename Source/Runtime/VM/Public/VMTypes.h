#pragma once

#include <array>
#include <cstddef>
#include <memory>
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
#include <Stats.h>

#include "VMMacros.h"

struct lua_State;

// An argument VM::Call passes to a script function. A string is viewed and not copied,
// so it only has to outlive the call. Lua has one kind of number, so numbers are doubles.
using VMValue = std::variant<bool, double, std::string_view>;

/**
 * A cooked script: the Lua source AssetCompiler::WriteScript wraps in an asset. The VM compiles
 * it every time it runs it, and the asset stays as it was cooked.
 */
struct Script
{
    // 'SCRP' read as a little-endian u32: the header of a cooked script.
    static constexpr u32 AssetMagic = 0x50524353u;
    static constexpr u32 AssetVersion = 1;
    static constexpr std::string_view AssetName = "Script";

    // The path of the source the script was cooked from, such as Game/Scripts/Main.lua.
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

    static u64 GetMemorySize(const Script& script)
    {
        return sizeof(Script) + script.name.size() + script.source.size();
    }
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

// The value of a reference to something in the registry of the state that is not there.
// It is LUA_NOREF, which VM.cpp checks.
inline constexpr int VMNoReference = -2;

// A script the VM ran, which it keeps loaded.
struct VMScript
{
    AssetRef<Script> asset;

    // The name require ran the script under, or empty when RunScript ran it.
    std::string module;

    // The globals of a script that RunScript ran, which are its own, as a reference to
    // the table in the registry. A module runs in the globals of the VM, and has none.
    int environment = VMNoReference;

    // Set when the Update of the script raised an error, which stops it from raising the
    // same error every frame. The script being run or loaded again clears it.
    bool update_failed = false;

    // The same for the PreUpdate of the script.
    bool pre_update_failed = false;

    // The time of the Update of the script, as "Update: <name>" in the VM group. The name
    // is declared first, as the stat keeps a pointer to it and is destroyed before it.
    std::string update_stat_name;
    std::unique_ptr<StatCycle> update_stat;
};

// A Lua module a module of the engine registered with the VM. Both are string literals.
struct VMPreload
{
    std::string_view name;
    std::string_view source;
};

// The state of the VM. The VM functions run scripts against it. See VM.h.
struct VMContext
{
    lua_State* state = nullptr;

    // The modules registered with the VM, which it preloads as it starts, or as they
    // are registered when it has.
    std::vector<VMPreload> modules;

    // The scripts the VM ran, by asset.
    std::unordered_map<AssetId, VMScript> scripts;

    // The scripts RunScript ran, in the order of their first run, which is the order their
    // Update is called in.
    std::vector<AssetId> run_order;

    // The scripts of the VM whose assets were loaded again, which run again in the
    // next frame.
    std::unordered_set<AssetId> reloads;

    // Set when the Update of the globals raised an error, which stops it from raising
    // the same error every frame. A script that is run or loaded again clears it.
    bool update_failed = false;

    // The memory of the state, which is why it lives as long as the state.
    VMHeap heap;
};
