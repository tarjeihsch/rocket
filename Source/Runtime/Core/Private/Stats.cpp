#include <Stats.h>

#include <vector>

namespace
{
    // The share of the newest frame in the average, so a stat settles over about
    // the last twenty frames.
    constexpr double kAverageWeight = 0.1;

    // Function-local statics, so a stat or group registered during static
    // initialization does not depend on these lists being constructed first.
    std::vector<StatGroup*>& GroupRegistry()
    {
        static std::vector<StatGroup*> registry;

        return registry;
    }

    std::vector<StatBase*>& StatRegistry()
    {
        static std::vector<StatBase*> registry;

        return registry;
    }

    template<typename T>
    void Remove(std::vector<T*>& registry, T* item)
    {
        for (auto iterator = registry.begin(); iterator != registry.end(); ++iterator)
        {
            if (*iterator == item)
            {
                registry.erase(iterator);

                return;
            }
        }
    }
}

StatGroup::StatGroup(const char* display_name, CVar<bool>& control)
    : display_name(display_name), control(control)
{
    GroupRegistry().push_back(this);
}

StatGroup::~StatGroup()
{
    Remove(GroupRegistry(), this);
}

StatBase::StatBase(const char* name, StatGroup& group, StatType type)
    : name(name), group(group), type(type)
{
    StatRegistry().push_back(this);
}

StatBase::~StatBase()
{
    Remove(StatRegistry(), this);
}

void StatCycle::EndFrame()
{
    last = Timespan(ticks.exchange(0, std::memory_order_relaxed));
    last_calls = calls.exchange(0, std::memory_order_relaxed);

    average += (static_cast<double>(last.M_Ticks) - average) * kAverageWeight;

    if (last > peak)
    {
        peak = last;
    }
}

void StatFloat::EndFrame()
{
    last = value.load(std::memory_order_relaxed);

    average += (last - average) * static_cast<float>(kAverageWeight);

    if (last > peak)
    {
        peak = last;
    }
}

void StatCounter::EndFrame()
{
    last = count.exchange(0, std::memory_order_relaxed);

    average += (static_cast<float>(last) - average) * static_cast<float>(kAverageWeight);

    if (last > peak)
    {
        peak = last;
    }
}

std::span<StatGroup* const> Stats::GetGroups()
{
    return GroupRegistry();
}

std::span<StatBase* const> Stats::GetStats()
{
    return StatRegistry();
}

void Stats::EndFrame()
{
    for (StatGroup* group : GroupRegistry())
    {
        group->Sync();
    }

    for (StatBase* stat : StatRegistry())
    {
        stat->EndFrame();
    }
}
