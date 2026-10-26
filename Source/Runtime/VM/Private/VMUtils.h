#pragma once

#include <lua.hpp>

#include <VMTypes.h>

// Calls the function that lies under the argument_count arguments on top of the stack,
// and discards what it returns. An error is logged with the traceback of where it was
// raised, and the call returns false.
bool ProtectedCall(lua_State* state, int argument_count);

// Runs a chunk that a load function left on top of the stack, from the status it
// returned. A chunk that did not load has its error on the stack instead, which is logged.
bool RunChunk(lua_State* state, int load_status);

// Compiles a script and leaves the chunk on top of the stack, or the error when it does
// not compile. The chunk is named after the source the script was cooked from, so its
// errors and tracebacks show the file that was written. Returns the status of the load.
int LoadScript(lua_State* state, const Script& script);

// Takes the result of LoadScript off the stack, for a caller that only wants to know
// if the script compiles. The error of one that does not is logged.
bool CheckLoaded(lua_State* state, int load_status);

// Pushes the value as a Lua boolean, number or string.
void PushValue(lua_State* state, const VMValue& value);

// The allocator of a Lua state, with the VMHeap as its user data. A block is pooled by
// its size class or comes from the C heap, and an allocation that would take the
// scripts past the limit of the heap fails, as Lua expects of an allocator out of
// memory. Lua passes the size of a block back when it frees or resizes it, so blocks
// carry no header.
void* VMAllocate(void* heap, void* block, size_t old_size, size_t new_size);

// Gives the chunks of the heap back. The state has to be closed first, as it still
// holds blocks of them.
void FreeHeap(VMHeap& heap);

// Reports an error that no protected call caught, which ends the process.
int Panic(lua_State* state);

// Records the memory of the heap for the overlay of the stats.
void RecordHeapStats(const VMHeap& heap);
