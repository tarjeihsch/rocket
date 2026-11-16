#pragma once

#include <CoreTypes.h>

// The order work runs in each frame. Boot order lives in the module registry;
// this is the one list that says what a frame does, so a module registers the
// work it owns in Init and takes it back in Shutdown instead of being ticked
// because it happens to sit in the module list.
namespace TickScheduler
{
    enum class Stage : u8
    {
        PreSimulation,   // pump the OS queue, pump assets, read the frame's input
        Simulation,      // step physics, then run the world's systems
        PostSimulation,  // retire what the frame produced
        Render,          // draw the frame

        Count
    };

    // A registered function drives state the registering module owns and
    // resolves it when it runs, so it cannot outlive the thing it drives. That
    // is what makes a plain function pointer the right type here: no captures,
    // no state to dangle.
    using Function = void (*)(float delta_time);

    // Lower priority runs first. Functions that share a stage and priority run in
    // the order they were registered, which is the order the modules booted in.
    void Register(Stage stage, i32 priority, const char* name, Function function);

    // Idempotent, so a teardown that never registered still unwinds.
    void Unregister(const char* name);

    // Runs every stage in the order the stages are declared above.
    CORE_API void Run(float delta_time);
}
