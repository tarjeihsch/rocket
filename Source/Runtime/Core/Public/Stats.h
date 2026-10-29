#pragma once

#include <CoreTypes.h>

#include <atomic>
#include <span>

#include <CVar.h>
#include <Utils/Time.h>

// Compiles the stats out when 0: the macros below expand to nothing, so the
// instrumented code carries no clock reads, atomics or registry.
#ifndef STATS_ENABLED
#define STATS_ENABLED 1
#endif

// Named numbers a system records while it runs, and an overlay shows. A stat
// belongs to a group, and a group is turned on or off as a whole by its variable,
// stats_<group>, from the console; a stat in a group that is off records nothing.
//
//   DECLARE_STAT_GROUP(Physics, "Physics");
//   DECLARE_CYCLE_STAT(Step, "Step", Physics);
//   DECLARE_FLOAT_STAT(Accumulator, "Accumulator (ms)", Physics);
//   DECLARE_COUNTER_STAT(Events, "Move Events", Physics);
//
//   SCOPE_CYCLE_COUNTER(Step);
//   SET_FLOAT_STAT(Accumulator, 3.5f);
//   ADD_COUNTER_STAT(Events, 4);
//
// A group is shared between files with DECLARE_STAT_GROUP_EXTERN. A stat is
// private to the file that declares it. The variable of a group is declared with
// it, so DECLARE_STAT_GROUP(GPU, ...) names its variable stats_GPU, which the
// console finds in any case.
//
// Recording is safe from any thread. The values a stat reports are those of the
// last finished frame: Stats::EndFrame latches them, so a reader sees one
// consistent frame, and a sample recorded while it runs lands in the next one.

class StatGroup
{
public:
    StatGroup(const char* display_name, CVar<bool>& control);
    ~StatGroup();

    StatGroup(const StatGroup&) = delete;
    StatGroup& operator=(const StatGroup&) = delete;

    const char* GetDisplayName() const { return display_name; }

    bool IsEnabled() const { return enabled.load(std::memory_order_relaxed); }

    // Takes the variable's value, so a change shows from the next frame's end.
    void Sync() { enabled.store(control.Get(), std::memory_order_relaxed); }

private:
    const char* display_name;
    CVar<bool>& control;
    std::atomic<bool> enabled = false;
};

enum class StatType : u8
{
    Cycle,
    Float,
    Counter
};

class StatBase
{
public:
    StatBase(const char* name, StatGroup& group, StatType type);
    virtual ~StatBase();

    StatBase(const StatBase&) = delete;
    StatBase& operator=(const StatBase&) = delete;

    const char* GetName() const { return name; }
    StatGroup& GetGroup() const { return group; }
    StatType GetType() const { return type; }

    // Moves what was recorded since the last call into the values the stat
    // reports.
    virtual void EndFrame() = 0;

private:
    const char* name;
    StatGroup& group;
    StatType type;
};

// The time spent in a scope, summed over the calls of a frame.
class StatCycle final : public StatBase
{
public:
    StatCycle(const char* name, StatGroup& group)
        : StatBase(name, group, StatType::Cycle)
    {
    }

    void Add(Timespan time)
    {
        ticks.fetch_add(time.M_Ticks, std::memory_order_relaxed);
        calls.fetch_add(1, std::memory_order_relaxed);
    }

    void EndFrame() override;

    Timespan GetLast() const { return last; }
    Timespan GetAverage() const { return Timespan(static_cast<u64>(average)); }
    Timespan GetPeak() const { return peak; }
    u32 GetCalls() const { return last_calls; }

private:
    std::atomic<u64> ticks = 0;
    std::atomic<u32> calls = 0;

    Timespan last;
    double average = 0.0;
    Timespan peak;
    u32 last_calls = 0;
};

// The latest value recorded in a frame.
class StatFloat final : public StatBase
{
public:
    StatFloat(const char* name, StatGroup& group)
        : StatBase(name, group, StatType::Float)
    {
    }

    void Set(float new_value) { value.store(new_value, std::memory_order_relaxed); }

    void EndFrame() override;

    float GetLast() const { return last; }
    float GetAverage() const { return average; }
    float GetPeak() const { return peak; }

private:
    std::atomic<float> value = 0.0f;

    float last = 0.0f;
    float average = 0.0f;
    float peak = 0.0f;
};

// A count summed over a frame, which starts again from zero in the next one.
class StatCounter final : public StatBase
{
public:
    StatCounter(const char* name, StatGroup& group)
        : StatBase(name, group, StatType::Counter)
    {
    }

    void Add(i32 amount) { count.fetch_add(amount, std::memory_order_relaxed); }

    void EndFrame() override;

    i32 GetLast() const { return last; }
    float GetAverage() const { return average; }
    i32 GetPeak() const { return peak; }

private:
    std::atomic<i32> count = 0;

    i32 last = 0;
    float average = 0.0f;
    i32 peak = 0;
};

// Times the scope it lives in, unless its group is hidden.
class StatCycleScope
{
public:
    explicit StatCycleScope(StatCycle& stat)
        : stat(stat.GetGroup().IsEnabled() ? &stat : nullptr)
    {
        if (this->stat != nullptr)
        {
            start = Clock::GetTicks();
        }
    }

    ~StatCycleScope()
    {
        if (stat != nullptr)
        {
            stat->Add(Clock::GetDelta(start, Clock::GetTicks()));
        }
    }

    StatCycleScope(const StatCycleScope&) = delete;
    StatCycleScope& operator=(const StatCycleScope&) = delete;

private:
    StatCycle* stat;
    u64 start = 0;
};

namespace Stats
{
    // Registration order, for the overlay.
    std::span<StatGroup* const> GetGroups();
    std::span<StatBase* const> GetStats();

    // The values of a stat as numbers, for a reader that does not know its type. A cycle's
    // times are in milliseconds, and a counter's last and peak are whole numbers. Calls is the
    // count of a cycle's last frame, and 0 for the other types.
    double GetLast(const StatBase& stat);
    double GetAverage(const StatBase& stat);
    double GetPeak(const StatBase& stat);
    u32 GetCalls(const StatBase& stat);

    // Takes the groups' variables, then latches every stat. Called once per frame,
    // from the main thread, when the frame's work is done.
    void EndFrame();
}

#define STATS_CONCAT_INNER(a, b) a##b
#define STATS_CONCAT(a, b) STATS_CONCAT_INNER(a, b)

#if STATS_ENABLED

#define DECLARE_STAT_GROUP(Name, DisplayName) static CVar<bool> CVar_##Name("stats_" #Name, false); StatGroup StatGroup_##Name(DisplayName, CVar_##Name)
#define DECLARE_STAT_GROUP_EXTERN(Name) extern StatGroup StatGroup_##Name

#define DECLARE_CYCLE_STAT(Name, DisplayName, Group) static StatCycle Stat_##Name(DisplayName, StatGroup_##Group)
#define DECLARE_FLOAT_STAT(Name, DisplayName, Group) static StatFloat Stat_##Name(DisplayName, StatGroup_##Group)
#define DECLARE_COUNTER_STAT(Name, DisplayName, Group) static StatCounter Stat_##Name(DisplayName, StatGroup_##Group)

#define SCOPE_CYCLE_COUNTER(Name) StatCycleScope STATS_CONCAT(StatScope_, __LINE__)(Stat_##Name)
#define SET_FLOAT_STAT(Name, Value) do { if (Stat_##Name.GetGroup().IsEnabled()) { Stat_##Name.Set(Value); } } while (0)
#define ADD_COUNTER_STAT(Name, Amount) do { if (Stat_##Name.GetGroup().IsEnabled()) { Stat_##Name.Add(Amount); } } while (0)

#else

#define DECLARE_STAT_GROUP(Name, DisplayName) static_assert(true)
#define DECLARE_STAT_GROUP_EXTERN(Name) static_assert(true)

#define DECLARE_CYCLE_STAT(Name, DisplayName, Group) static_assert(true)
#define DECLARE_FLOAT_STAT(Name, DisplayName, Group) static_assert(true)
#define DECLARE_COUNTER_STAT(Name, DisplayName, Group) static_assert(true)

#define SCOPE_CYCLE_COUNTER(Name) ((void)0)
#define SET_FLOAT_STAT(Name, Value) ((void)0)
#define ADD_COUNTER_STAT(Name, Amount) ((void)0)

#endif
