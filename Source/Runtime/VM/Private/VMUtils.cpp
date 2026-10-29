#include "VMUtils.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <type_traits>
#include <variant>

#include <Log.h>
#include <Stats.h>

// Shared with VM.cpp, which declares the stats of the scripts in it.
DECLARE_STAT_GROUP(VM, "VM");
DECLARE_FLOAT_STAT(Memory, "Memory (KB)", VM);
DECLARE_COUNTER_STAT(Allocations, "Allocations", VM);

// Logs the error on top of the stack, and takes it off.
static void LogError(lua_State* state)
{
    Log::Error("[VM] %s\n", lua_tostring(state, -1));
    lua_pop(state, 1);
}

// The message handler of a protected call. It runs where the error was raised, which
// is gone by the time the call returns, so this is the only place to take the traceback.
static int Traceback(lua_State* state)
{
    luaL_traceback(state, state, lua_tostring(state, 1), 1);
    return 1;
}

bool ProtectedCall(lua_State* state, int argument_count)
{
    const int handler_index = lua_gettop(state) - argument_count;
    lua_pushcfunction(state, Traceback);
    lua_insert(state, handler_index);

    const int status = lua_pcall(state, argument_count, 0, handler_index);
    lua_remove(state, handler_index);

    if (status != 0)
    {
        LogError(state);
        return false;
    }

    return true;
}

bool RunChunk(lua_State* state, int load_status)
{
    if (load_status != 0)
    {
        LogError(state);
        return false;
    }

    return ProtectedCall(state, 0);
}

int LoadScript(lua_State* state, const Script& script)
{
    // The @ makes the name a file name for Lua, which shows it as it is.
    const std::string chunk_name = "@" + script.name;

    return luaL_loadbuffer(state, script.source.data(), script.source.size(), chunk_name.c_str());
}

bool CheckLoaded(lua_State* state, int load_status)
{
    if (load_status != 0)
    {
        LogError(state);
        return false;
    }

    lua_pop(state, 1);
    return true;
}

void PushValue(lua_State* state, const VMValue& value)
{
    std::visit([state](const auto& alternative)
    {
        using Alternative = std::decay_t<decltype(alternative)>;

        if constexpr (std::is_same_v<Alternative, bool>)
        {
            lua_pushboolean(state, alternative);
        }
        else if constexpr (std::is_same_v<Alternative, double>)
        {
            lua_pushnumber(state, alternative);
        }
        else
        {
            lua_pushlstring(state, alternative.data(), alternative.size());
        }
    }, value);
}

static constexpr std::align_val_t HeapAlignment{ VM_HEAP_GRANULARITY };

// The size class of a block of size bytes, which is not 0: class n holds the blocks of
// up to (n + 1) granules.
static size_t GetSizeClass(size_t size)
{
    return (size - 1) / VM_HEAP_GRANULARITY;
}

static void* AllocateBlock(VMHeap& heap, size_t size)
{
    if (size > VM_HEAP_MAX_BLOCK)
    {
        return std::malloc(size);
    }

    VMHeapBlock*& free_block = heap.free_blocks[GetSizeClass(size)];

    if (free_block != nullptr)
    {
        VMHeapBlock* block = free_block;
        free_block = block->next;
        return block;
    }

    const size_t block_size = (GetSizeClass(size) + 1) * VM_HEAP_GRANULARITY;

    if (static_cast<size_t>(heap.end - heap.cursor) < block_size)
    {
        // What is left of the chunk is too small for this class, and is let go. The
        // allocator does not throw, as the Lua that calls it has no handler for that.
        u8* chunk = static_cast<u8*>(::operator new(VM_HEAP_CHUNK_SIZE, HeapAlignment, std::nothrow));

        if (chunk == nullptr)
        {
            return nullptr;
        }

        *reinterpret_cast<void**>(chunk) = heap.chunks;
        heap.chunks = chunk;
        heap.cursor = chunk + VM_HEAP_GRANULARITY;
        heap.end = chunk + VM_HEAP_CHUNK_SIZE;
    }

    void* block = heap.cursor;
    heap.cursor += block_size;
    return block;
}

static void FreeBlock(VMHeap& heap, void* block, size_t size)
{
    if (size > VM_HEAP_MAX_BLOCK)
    {
        std::free(block);
        return;
    }

    VMHeapBlock*& free_block = heap.free_blocks[GetSizeClass(size)];

    VMHeapBlock* freed = static_cast<VMHeapBlock*>(block);
    freed->next = free_block;
    free_block = freed;
}

// A block of another size class has to move, as the class it is freed to is taken from
// the size Lua passes. One that stays in its class, or stays on the C heap, is resized
// where it is.
static void* ResizeBlock(VMHeap& heap, void* block, size_t old_size, size_t new_size)
{
    if (old_size > VM_HEAP_MAX_BLOCK && new_size > VM_HEAP_MAX_BLOCK)
    {
        return std::realloc(block, new_size);
    }

    if (old_size <= VM_HEAP_MAX_BLOCK && new_size <= VM_HEAP_MAX_BLOCK && GetSizeClass(old_size) == GetSizeClass(new_size))
    {
        return block;
    }

    void* moved = AllocateBlock(heap, new_size);

    if (moved == nullptr)
    {
        return nullptr;
    }

    std::memcpy(moved, block, std::min<size_t>(old_size, new_size));
    FreeBlock(heap, block, old_size);

    return moved;
}

void* VMAllocate(void* user_data, void* block, size_t old_size, size_t new_size)
{
    VMHeap& heap = *static_cast<VMHeap*>(user_data);

    if (new_size == 0)
    {
        if (block != nullptr)
        {
            FreeBlock(heap, block, old_size);
            heap.used -= old_size;
        }

        return nullptr;
    }

    // Only growing is refused: shrinking has to work, so a script can free memory
    // after it ran out of it.
    if (new_size > old_size && heap.used + (new_size - old_size) > heap.limit)
    {
        return nullptr;
    }

    void* resized = block == nullptr ? AllocateBlock(heap, new_size) : ResizeBlock(heap, block, old_size, new_size);

    if (resized == nullptr)
    {
        return nullptr;
    }

    heap.used = heap.used - old_size + new_size;
    heap.peak = std::max<size_t>(heap.peak, heap.used);

    ADD_COUNTER_STAT(Allocations, 1);

    return resized;
}

void FreeHeap(VMHeap& heap)
{
    while (heap.chunks != nullptr)
    {
        void* chunk = heap.chunks;
        heap.chunks = *static_cast<void**>(chunk);

        ::operator delete(chunk, HeapAlignment);
    }
}

int Panic(lua_State* state)
{
    // The error can be any value, and only a string or a number has text.
    const char* message = lua_tostring(state, -1);

    Log::Error("[VM] Unprotected error in call to Lua API (%s)\n", message != nullptr ? message : "?");
    return 0;
}

void RecordHeapStats(const VMHeap& heap)
{
    SET_FLOAT_STAT(Memory, static_cast<float>(heap.used) / 1024.0f);
}
