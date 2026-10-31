#pragma once

#include <CoreTypes.h>
#include <Hash.h>

#include <string_view>

// A module owns one slice of the engine for the life of the process. It
// bootstraps what it owns in Init, gives it back in Shutdown, and registers the
// work it wants run in TickScheduler. It is never ticked itself, so boot order
// and frame order stay separate lists.
class IModule
{
public:
    virtual ~IModule() = default;

    // Names the module. The name identifies it, so the same module is only
    // registered once.
    virtual std::string_view GetName() const = 0;

    virtual void Init() {}
    virtual void Shutdown() {}

    // Identifies the module by hashing its name, so a module states its identity
    // in one place instead of restating it as a separate hash.
    u64 GetHashCode() const
    {
        return HashName(GetName());
    }
};

namespace Module
{
    // Registering is the boot: the module initializes as it registers, so the
    // order of these calls is the order the modules come up.
    void Register(IModule* module);

    // Hands the module back. Callers unwind in reverse registration order, so a
    // module still resolves what a module registered after it owns.
    void Unregister(IModule* module);

    bool IsRegistered(IModule* module);
    bool IsRegistered(std::string_view module_name);
}