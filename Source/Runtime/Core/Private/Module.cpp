#include <Module.h>

#include <vector>
#include <Assertion.h>
#include <Utils/Time.h>

#include "Log.h"

struct ModuleEntry
{
    IModule* module;
};

static std::vector<ModuleEntry> s_modules;

static ModuleEntry* FindModule(u64 hash)
{
    for (ModuleEntry& entry : s_modules)
    {
        if (entry.module->GetHashCode() == hash)
        {
            return &entry;
        }
    }

    return nullptr;
}

void Module::Register(IModule* module)
{
    // The name identifies a module, so registering it twice would boot it twice.
    ensure(FindModule(module->GetHashCode()) == nullptr);

    ModuleEntry entry;
    entry.module = module;

    s_modules.push_back(entry);

    const uint64_t start = Clock::GetTicks();

    module->Init();

    const Timespan init_time = Clock::GetDelta(start, Clock::GetTicks());

    const std::string_view name = module->GetName();

    Log::Printf("[Module] Registered %.*s in %.3f ms\n", static_cast<int>(name.size()), name.data(), init_time.ToMilliseconds());
}

void Module::Unregister(IModule* module)
{
    for (auto iterator = s_modules.begin(); iterator != s_modules.end(); ++iterator)
    {
        if (iterator->module == module)
        {
            s_modules.erase(iterator);

            module->Shutdown();

            return;
        }
    }
}
