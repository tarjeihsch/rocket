#include <TickScheduler.h>

#include <array>
#include <cstring>
#include <memory>
#include <vector>
#include <Assertion.h>

#include "Log.h"
#include "Stats.h"

struct TickEntry
{
    i32 priority;

    const char* name;

    TickScheduler::Function function;

#if STATS_ENABLED
    // Owned here and not by a static, so it goes with the entry on Unregister.
    std::unique_ptr<StatCycle> stat;
#endif
};

DECLARE_STAT_GROUP(Tick, "Tick");
DECLARE_CYCLE_STAT(Frame, "Frame", Tick);

static const char* const kStageNames[] =
{
    "PreSimulation",
    "Simulation",
    "PostSimulation",
    "Render"
};

// One list per stage, so the stage order is the order the stages are declared
// in and a frame never sorts.
static std::array<std::vector<TickEntry>, static_cast<size_t>(TickScheduler::Stage::Count)> s_stages;

// A name identifies a subscription, so the same name cannot be registered in two
// stages either: Unregister would have nothing to choose between them.
static bool ContainsName(const char* name)
{
    for (const std::vector<TickEntry>& entries : s_stages)
    {
        for (const TickEntry& entry : entries)
        {
            if (std::strcmp(entry.name, name) == 0)
            {
                return true;
            }
        }
    }

    return false;
}

void TickScheduler::Register(Stage stage, i32 priority, const char* name, Function function)
{
    ensure(function != nullptr);
    ensure(name != nullptr);
    ensure(stage < Stage::Count); // Count is not a stage to register in.

    // A second registration under the same name would run the work twice.
    ensure(!ContainsName(name));

    std::vector<TickEntry>& entries = s_stages[static_cast<size_t>(stage)];

    // The stage stays ordered by priority, so a frame walks it without sorting
    // or allocating. Inserting after equals leaves ties in registration order.
    TickEntry entry{ priority, name, function };

#if STATS_ENABLED
    entry.stat = std::make_unique<StatCycle>(name, StatGroup_Tick);
#endif

    size_t index = 0;

    while (index < entries.size() && entries[index].priority <= priority)
    {
        ++index;
    }

    entries.insert(entries.begin() + index, std::move(entry));

    Log::Printf("[Tick] %s -> %s (%d)\n", name, kStageNames[static_cast<size_t>(stage)], priority);
}

void TickScheduler::Unregister(const char* name)
{
    for (std::vector<TickEntry>& entries : s_stages)
    {
        for (auto iterator = entries.begin(); iterator != entries.end(); ++iterator)
        {
            if (std::strcmp(iterator->name, name) == 0)
            {
                entries.erase(iterator);

                return;
            }
        }
    }
}

void TickScheduler::Run(float delta_time)
{
    {
        SCOPE_CYCLE_COUNTER(Frame);

        for (const std::vector<TickEntry>& entries : s_stages)
        {
            for (const TickEntry& entry : entries)
            {
#if STATS_ENABLED
                StatCycleScope scope(*entry.stat);
#endif

                entry.function(delta_time);
            }
        }
    }

    Stats::EndFrame();
}
