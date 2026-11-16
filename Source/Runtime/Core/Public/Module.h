#pragma once

#include <CoreTypes.h>
#include <Hash.h>

#include <span>
#include <string_view>

class IModule;

namespace Module
{
    // Adds the module to the table of the ones there are. Each module does it as the
    // program starts, so it is found by name before anything registers it.
    CORE_API void Attach(IModule* module);
}

// A module owns one slice of the engine for the life of the process. It
// bootstraps what it owns in Init, gives it back in Shutdown, and registers the
// work it wants run in TickScheduler. It is never ticked itself, so boot order
// and frame order stay separate lists.
//
// There is one of each module, declared with DECLARE_MODULE, and it is named after
// its class. Registering it is what starts it.
class IModule
{
public:
    explicit IModule(std::string_view name)
        : name(name)
    {
        Module::Attach(this);
    }

    virtual ~IModule() = default;

    IModule(const IModule&) = delete;
    IModule& operator=(const IModule&) = delete;

    // The name identifies the module, so the same module is only registered once.
    std::string_view GetName() const
    {
        return name;
    }

    virtual void Init() {}
    virtual void Shutdown() {}

    // Identifies the module by hashing its name, so a module states its identity
    // in one place instead of restating it as a separate hash.
    u64 GetHashCode() const
    {
        return HashName(GetName());
    }

private:
    std::string_view name;
};

// Declares the one instance of a module, which attaches itself as the program starts
// under the name of its class. It belongs in the module's source file, never in a
// header, where each file that includes it would declare one more. A module that is
// only found by name is linked from a static library only when the library is linked
// in whole.
#define DECLARE_MODULE(Type) static Type Module_##Type(#Type)

namespace Module
{
    // The module of the name. It must be attached.
    CORE_API IModule* GetModule(std::string_view name);

    // Every attached module, registered or not, in the order they attached.
    std::span<IModule* const> GetAll();

    // Registering is the boot: the module initializes as it registers, so the
    // order of these calls is the order the modules come up.
    CORE_API void Register(IModule* module);

    // Hands the module back. Callers unwind in reverse registration order, so a
    // module still resolves what a module registered after it owns.
    CORE_API void Unregister(IModule* module);

    bool IsRegistered(IModule* module);
    bool IsRegistered(std::string_view module_name);
}
