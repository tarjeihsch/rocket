#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

#include <VMMacros.h>
#include <VMTypes.h>
#include <World.hpp>

// A LuaJIT VM that runs the scripts of the game. Everything in it is for the main
// thread. The scripts are assets: Scripts/Main.lua is cooked to Scripts/Main.script,
// and require("a.b") runs Scripts/a/b.script. A script calls into the engine through
// the C bridge below, with the FFI:
//
//     local ffi = require("ffi")
//     ffi.C.VM_Log("hello")
//
// An error of a script is logged with its traceback, and the function that ran the
// script returns false.
//
// Every frame, in the Simulation stage after the world's systems, the VM calls the
// global function Update(delta_time) if the scripts define one, with the seconds of the
// frame. An Update that raises an error is logged and not called again, so one error
// does not fill the log with a frame's worth of the same, until a script is run or
// loaded again.
//
// Scripts work on the worlds and the components the game registers, through the ecs
// module. There is no default world: a script picks one by the name it was registered
// with, and every call is a method of the world it works on.
//
//     local ecs = require("ecs")
//     local level = ecs.World("Level")
//     local Transform = level:Component("Transform")
//
//     local actor = level:AddActor()
//     local transform = level:AddComponent(actor, Transform)
//     transform.location.x = 5
//
//     for actor, transform in level:Each(Transform) do ... end
//
// AddActor returns nil when the world is full. AddComponent and GetComponent return a
// pointer to the component in the world, or nil, so a script writes the component by
// writing the fields of the pointer. The pointer is good until a component of that type
// is removed from the world, or the world is cleared or loaded, so a script gets it
// where it uses it and does not keep it across frames. An actor ID belongs to its world,
// and the ID of a removed actor is given to the next actor the world adds. The handle of
// a component belongs to its world, and a call with the handle of another is an error,
// as is a world or a component that is not registered.
namespace VM
{
    // Creates the Lua state and opens its libraries, the FFI and the JIT among them,
    // and declares the C bridge to the FFI. The VM module calls them.
    void Initialize();
    void Shutdown();

    // Loads a script asset and runs it. The VM keeps it loaded. Returns false when the
    // asset does not load or the script fails, which is also logged. A script that
    // failed is still the script the VM ran.
    bool RunScript(ScriptHandle script);

    // Runs source. The chunk name is what errors call the source by.
    bool RunString(std::string_view source, const char* chunk_name);

    // Calls a global function of the scripts, and discards what it returns.
    bool Call(std::string_view function, std::span<const VMValue> arguments = {});

    // The bytes the scripts hold, and the most they held. The memory of the JIT's machine
    // code is not among them, as LuaJIT takes it from the system itself.
    size_t GetMemoryUsed();
    size_t GetMemoryPeak();

    // Caps the memory of the scripts, VM_MEMORY_LIMIT by default. An allocation past the
    // cap fails, which a script sees as an out of memory error that its caller can
    // catch. Memory held past a lowered cap is not taken back, but cannot grow.
    void SetMemoryLimit(size_t bytes);

    // Registers a world built by the typed overloads below, under a unique name.
    void RegisterWorld(VMWorld world);

    // Registers a component built by the typed overload below in the registered world at
    // that address, under a name that is unique in the world. The members are the body
    // of a C struct, declared to the FFI so that scripts can reach the fields. They have
    // to lay the component out as the C++ type is, and the size is checked: a component
    // that does not match is logged and not registered.
    void RegisterComponent(void* world, VMComponent component, std::string_view members);

    // Makes a world visible to scripts under a name.
    template<size_t MaxActorCount>
    void RegisterWorld(std::string_view name, TWorld<MaxActorCount>& world)
    {
        using WorldType = TWorld<MaxActorCount>;

        VMWorld entry;
        entry.name = name;
        entry.world = &world;
        entry.add_actor = [](void* world) { return static_cast<WorldType*>(world)->AddActor(); };
        entry.remove_actor = [](void* world, ActorID actor) { static_cast<WorldType*>(world)->RemoveActor(actor); };
        entry.is_valid = [](void* world, ActorID actor) { return static_cast<WorldType*>(world)->IsValidActor(actor); };
        entry.actor_count = [](void* world) { return static_cast<u32>(static_cast<WorldType*>(world)->GetActorCount()); };

        RegisterWorld(std::move(entry));
    }

    // Makes T a component of a registered world, under a name. The world has to be
    // registered first. A component that owns something outside the world, or needs more
    // than its default value to be usable, does not belong here.
    template<typename T, size_t MaxActorCount>
    void RegisterComponent(TWorld<MaxActorCount>& world, std::string_view name, std::string_view members)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        static_assert(ComponentRegistryCapable<T>);

        using WorldType = TWorld<MaxActorCount>;

        VMComponent entry;
        entry.name = name;
        entry.size = sizeof(T);
        entry.has = [](void* world, ActorID actor) { return static_cast<WorldType*>(world)->template HasComponent<T>(actor); };

        // AddComponent does not check that the set has room, so a script cannot be left
        // to find out. The bridge has seen that the actor has no such component.
        entry.add = [](void* world, ActorID actor) -> void*
        {
            WorldType& typed = *static_cast<WorldType*>(world);

            if (typed.template GetComponentCount<T>() >= SparseComponentSetTypeTraits<T>::count)
            {
                return nullptr;
            }

            typed.AddComponent(actor, T());
            return &typed.template GetComponent<T>(actor);
        };

        entry.get = [](void* world, ActorID actor) -> void* { return &static_cast<WorldType*>(world)->template GetComponent<T>(actor); };
        entry.remove = [](void* world, ActorID actor) { static_cast<WorldType*>(world)->template RemoveComponent<T>(actor); };

        // The set counts the positions of removed actors too, so the actors are counted
        // the way a query finds them.
        entry.count = [](void* world) -> u32
        {
            u32 count = 0;
            static_cast<WorldType*>(world)->template ForEach<T>([&count](ActorID, T&) { ++count; });
            return count;
        };

        entry.actors = [](void* world, ActorID* actors, u32 capacity) -> u32
        {
            u32 written = 0;

            static_cast<WorldType*>(world)->template ForEach<T>([&](ActorID actor, T&)
            {
                if (written < capacity)
                {
                    actors[written++] = actor;
                }
            });

            return written;
        };

        RegisterComponent(&world, std::move(entry), members);
    }
}

// Initializes the VM, and shuts it down.
class IModule* GetVMModule();

// The C bridge: what a script calls in the engine. The FFI trusts what it is told, so
// each function here is declared to it as well, in VM.cpp, and a change to one is a
// change to the other. A function of the bridge does not call back into Lua.
extern "C"
{
    // Writes the message to the terminal and to the console.
    VM_API void VM_Log(const char* message);

    // Write the message as Log::Warning and Log::Error do.
    VM_API void VM_LogWarning(const char* message);
    VM_API void VM_LogError(const char* message);

    // Runs a line as the console does: as a command, or as setting a variable.
    // Returns whether the line was either.
    VM_API bool VM_RunCommand(const char* line);

    // The ecs module is made of these. A world and a component are named by the index
    // they were registered at, which the Find functions give, and 0xFFFFFFFF is the
    // answer to a name there is nothing registered under, and the ID of no actor. The
    // other functions answer a world or a component that is not registered, an actor
    // that is not live in the world, and a component the actor does not have, with
    // nothing: 0xFFFFFFFF, false, 0 or null. A component is returned as a pointer to it
    // in the world, which is good until a component of that type is removed from the
    // world.
    VM_API uint32_t VM_FindWorld(const char* name);

    VM_API uint32_t VM_AddActor(uint32_t world);
    VM_API void VM_RemoveActor(uint32_t world, uint32_t actor);
    VM_API bool VM_IsValidActor(uint32_t world, uint32_t actor);
    VM_API uint32_t VM_GetActorCount(uint32_t world);

    VM_API uint32_t VM_FindComponent(uint32_t world, const char* name);

    // Adds a component with its default value, and answers null if the actor has one
    // already or the set of the component is full.
    VM_API void* VM_AddComponent(uint32_t world, uint32_t actor, uint32_t component);

    VM_API void* VM_GetComponent(uint32_t world, uint32_t actor, uint32_t component);
    VM_API bool VM_HasComponent(uint32_t world, uint32_t actor, uint32_t component);
    VM_API bool VM_RemoveComponent(uint32_t world, uint32_t actor, uint32_t component);

    // The actors that have the component, and a write of them, up to the capacity of
    // the array, which answers how many it wrote.
    VM_API uint32_t VM_GetComponentCount(uint32_t world, uint32_t component);
    VM_API uint32_t VM_GetComponentActors(uint32_t world, uint32_t component, uint32_t* actors, uint32_t capacity);
}
