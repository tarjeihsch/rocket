#include <Module.h>

#include <vector>
#include <Assertion.h>
#include <Utils/Time.h>

#include "Log.h"
#include "Module.h"
#include "Module.h"

struct ModuleEntry
{
    IModule* module;
};

// TODO: Use an unordered map, hash key set to IModule::GetHashCode()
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

bool Module::IsRegistered(IModule *module)
{
    for (auto iterator = s_modules.begin(); iterator != s_modules.end(); ++iterator)
    {
        if (iterator->module->GetName() == module->GetName())
        {
            return true;
        }
    }
    return false;
}

bool Module::IsRegistered(std::string_view module_name)
{
    for (auto iterator = s_modules.begin(); iterator != s_modules.end(); ++iterator)
    {
        if (iterator->module->GetName() == module_name)
        {
            return true;
        }
    }
    return false;
}
