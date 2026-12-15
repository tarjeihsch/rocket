#pragma once

#include <cstddef>
#include <span>
#include <string_view>

#include <VMMacros.h>
#include <VMTypes.h>

// A LuaJIT VM that runs the scripts of the game. Everything in it is for the main
// thread. The scripts are assets: Scripts/Main.lua of the Game mount is cooked to
// Game/Scripts/Main.script, and require("Game.a.b") runs Game/Scripts/a/b.script. A
// script calls into the engine through the C bridge below, with the FFI:
//
//     local ffi = require("ffi")
//     ffi.C.VM_Log("hello")
//
// An error of a script is logged with its traceback, and the function that ran the
// script returns false.
//
// A script that RunScript runs has globals of its own: what it defines is its, and it
// reads those of the VM where it has none. So each script can define a function Update.
// Every frame, in the Simulation stage after the world's systems, the VM calls the global
// Update(delta_time) of the VM, which RunString defines, and then the Update each script
// defined while it ran, in the order the scripts were first run, with the seconds of the
// frame. An Update that raises an error is logged and not called again, so one error does
// not fill the log with a frame's worth of the same, until its script is run or loaded
// again. The Update of the others go on.
//
// A script can also define PreUpdate(delta_time), which the VM calls every frame in the PreSimulation
// stage, behind the new frame of the UI and before the world's systems, in the order the scripts were
// first run. A script that declares widgets of its own, or captures the input of a device so the game
// does not read it, does so there, since the systems of the game have read the input by Update. It fails
// and stops as an Update does.
//
// A script can also define Init and Shutdown. Init is called once, with no arguments, right
// after the script runs for the first time and before its Update is first called, and not
// when the script is run or loaded again, as it keeps its globals. Shutdown is called as the
// VM shuts down, for each script in the reverse of the order the scripts were run in. Both
// are optional, and one that raises an error is logged, and the others still go on.
//
// The modules that scripts require besides the scripts are registered by the modules
// that provide them, with RegisterModule. The ecs, input and ui modules are three of them.
namespace VM
{
    // Creates the Lua state and opens its libraries, the FFI and the JIT among them,
    // and declares the C bridge to the FFI. The VM module calls them.
    void Initialize();
    void Shutdown();

    // Loads a script asset and runs it in its globals. The VM keeps it loaded, and runs it
    // again in the same globals when its asset is loaded again. Returns false when the
    // asset does not load or the script fails, which is also logged. A script that
    // failed is still the script the VM ran.
    bool RunScript(ScriptHandle script);

    // Runs source. The chunk name is what errors call the source by.
    bool RunString(std::string_view source, const char* chunk_name);

    // Calls a global function of the VM, and discards what it returns. What a script
    // defines is in its own globals, and is not there.
    bool Call(std::string_view function, std::span<const VMValue> arguments = {});

    // Calls the function each script defined under the name, in the order the scripts were
    // run in, as BeginLevel is called. A script without it is skipped, and one that fails is
    // logged and does not stop the others. Returns false when any failed.
    bool CallScripts(std::string_view name, std::span<const VMValue> arguments = {});

    // The bytes the scripts hold, and the most they held. The memory of the JIT's machine
    // code is not among them, as LuaJIT takes it from the system itself.
    size_t GetMemoryUsed();
    size_t GetMemoryPeak();

    // Caps the memory of the scripts, VM_MEMORY_LIMIT by default. An allocation past the
    // cap fails, which a script sees as an out of memory error that its caller can
    // catch. Memory held past a lowered cap is not taken back, but cannot grow.
    void SetMemoryLimit(size_t bytes);

    // Makes a Lua module visible to require under a name, as the chunk of its source. The
    // module runs the first time it is required, and then keeps its value, as any module
    // does. A module can be registered before the VM is initialized, which loads it as it
    // starts, or after, which loads it at once. The VM keeps the name and the source until
    // it shuts down, so they are string literals.
    void RegisterModule(std::string_view name, std::string_view source);
}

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

    // Sets a variable as the console does with a line that names one. Returns whether the
    // line did.
    VM_API bool VM_SetVariable(const char* line);

    // Writes the message and a newline to the terminal only, not the console.
    VM_API void VM_LogTerminal(const char* message);

    // The commands and the variables by their index, in the order they were registered, for
    // the console to suggest a name from. A name is valid until the program ends.
    VM_API uint32_t VM_GetCommandCount();
    VM_API const char* VM_GetCommandName(uint32_t index);
    VM_API uint32_t VM_GetVariableCount();
    VM_API const char* VM_GetVariableName(uint32_t index);

    // Writes the value of the variable with the name, as text, to the buffer, cut to its
    // capacity. Names ignore case. Returns whether there is such a variable.
    VM_API bool VM_GetVariableValue(const char* name, char* buffer, uint32_t capacity);
}
