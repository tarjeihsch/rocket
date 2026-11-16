#include <Stats.h>

#include <algorithm>
#include <vector>

#include <Assertion.h>

#include <Math/MathTypes.h>

#include "Math/MathTypes.h"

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

void StatMemory::EndFrame()
{
    last = value.load(std::memory_order_relaxed);

    average += (static_cast<double>(last) - average) * kAverageWeight;

    if (last > peak)
    {
        peak = last;
    }
}

StatTableWriter::StatTableWriter(std::span<const StatColumn> columns)
    : columns(columns)
{
    Clear();
}

void StatTableWriter::Clear()
{
    cells.clear();
    characters.assign(1, '\0');
    row_count = 0;
}

bool StatTableWriter::Expects(bool text) const
{
    const size_t column = cells.size() - static_cast<size_t>(row_count) * columns.size();
    const bool fits = column < columns.size() && (columns[column].type == StatColumnType::Text) == text;

    ensure(fits, "Cell %zu of a stat table row is not a %s", column, text ? "text" : "number");

    return fits;
}

void StatTableWriter::Text(std::string_view text)
{
    if (!Expects(true))
    {
        return;
    }

    cells.push_back({ 0.0, static_cast<u32>(characters.size()) });
    characters.insert(characters.end(), text.begin(), text.end());
    characters.push_back('\0');
}

void StatTableWriter::Number(double number)
{
    if (!Expects(false))
    {
        return;
    }

    cells.push_back({ number, 0 });
}

void StatTableWriter::EndRow()
{
    const size_t committed = static_cast<size_t>(row_count) * columns.size();
    const bool complete = cells.size() == committed + columns.size();

    ensure(complete, "A stat table row has %zu cells, not %zu", cells.size() - committed, columns.size());

    if (!complete)
    {
        cells.resize(committed);

        return;
    }

    ++row_count;
}

const StatTableWriter::Cell* StatTableWriter::Find(u32 row, u32 column) const
{
    if (row >= row_count || column >= columns.size())
    {
        return nullptr;
    }

    return &cells[static_cast<size_t>(row) * columns.size() + column];
}

void StatTable::EndFrame()
{
    writer.Clear();

    if (GetGroup().IsEnabled())
    {
        fill(writer);
    }
}

void StatImageArray::EndFrame()
{
    if (!GetGroup().IsEnabled())
    {
        std::fill(thumbnails.begin(), thumbnails.end(), Thumbnail());
    }
}

double StatTable::GetNumber(u32 row, u32 column) const
{
    const StatTableWriter::Cell* cell = writer.Find(row, column);

    return cell != nullptr ? cell->number : 0.0;
}

const char* StatTable::GetText(u32 row, u32 column) const
{
    const StatTableWriter::Cell* cell = writer.Find(row, column);

    return writer.characters.data() + (cell != nullptr ? cell->text : 0);
}

StatTimeline::StatTimeline(const char* name, StatGroup& group)
    : StatBase(name, group, StatType::Timeline), frame_start(Clock::GetTicks()), frame_end(frame_start)
{
}

void StatTimeline::Add(u32 track, u64 start, u64 end)
{
    if (track >= kMaxTimelineTracks)
    {
        return;
    }

    Track& written = tracks[track];

    const u32 head = written.head.load(std::memory_order_relaxed);
    Slot& slot = written.ring[head % kTimelineSpanCapacity];

    // Release, so a frame end that reads either field also sees the head before it,
    // and knows the slot may be torn.
    slot.start.store(start, std::memory_order_release);
    slot.end.store(end, std::memory_order_release);

    written.head.store(head + 1, std::memory_order_release);
}

void StatTimeline::SetTrackCount(u32 count)
{
    track_count = Math::Min(count, kMaxTimelineTracks);
}

u32 StatTimeline::TakeSpans(Track& track, TimelineSpan* spans)
{
    const u32 head = track.head.load(std::memory_order_acquire);
    u32 first = track.read;

    if (head - first > kTimelineSpanCapacity)
    {
        first = head - kTimelineSpanCapacity;
    }

    u32 count = 0;

    for (u32 index = first; index != head; ++index)
    {
        const Slot& slot = track.ring[index % kTimelineSpanCapacity];

        spans[count++] = { slot.start.load(std::memory_order_relaxed), slot.end.load(std::memory_order_relaxed) };
    }

    track.read = head;

    // The thread may have come round the ring while it was read. The spans it
    // reached since may be torn, and so may the one it is writing, which its head
    // does not count yet.
    std::atomic_thread_fence(std::memory_order_acquire);
    const u32 reached = track.head.load(std::memory_order_relaxed) + 1 - kTimelineSpanCapacity;

    if (static_cast<i32>(reached - first) <= 0)
    {
        return count;
    }

    const u32 torn = Math::Min(reached - first, count);

    std::copy(spans + torn, spans + count, spans);

    return count - torn;
}

void StatTimeline::AppendSpan(Track& track, const TimelineSpan& span, u64 gap)
{
    if (track.history_count > 0)
    {
        TimelineSpan& newest = track.history[(track.history_first + track.history_count - 1) % kTimelineHistoryCapacity];

        if (span.start <= newest.end + gap && span.end + gap >= newest.start)
        {
            newest.start = Math::Min(newest.start, span.start);
            newest.end = Math::Max(newest.end, span.end);

            return;
        }
    }

    // The oldest span is the next to expire, so a full history gives it up.
    if (track.history_count == kTimelineHistoryCapacity)
    {
        track.history_first = (track.history_first + 1) % kTimelineHistoryCapacity;
        --track.history_count;
    }

    track.history[(track.history_first + track.history_count) % kTimelineHistoryCapacity] = span;
    ++track.history_count;
}

void StatTimeline::ExpireSpans(Track& track, u64 start)
{
    while (track.history_count > 0 && track.history[track.history_first].end < start)
    {
        track.history_first = (track.history_first + 1) % kTimelineHistoryCapacity;
        --track.history_count;
    }
}

void StatTimeline::EndFrame()
{
    frame_start = frame_end;
    frame_end = Clock::GetTicks();

    const u64 window = kTimelineHistory.M_Ticks * Clock::GetFrequency() / TICK_S;
    const u64 gap = window / kTimelineHistoryCapacity;

    history_start = frame_end > window ? frame_end - window : 0;

    const bool enabled = GetGroup().IsEnabled();

    std::array<TimelineSpan, kTimelineSpanCapacity> taken;

    u64 ticks = 0;
    u32 calls = 0;

    for (u32 index = 0; index < track_count; ++index)
    {
        Track& track = tracks[index];
        const u32 count = TakeSpans(track, taken.data());

        if (!enabled)
        {
            track.history_first = 0;
            track.history_count = 0;

            continue;
        }

        for (u32 span = 0; span < count; ++span)
        {
            const u64 start = std::clamp(taken[span].start, frame_start, frame_end);
            const u64 end = std::clamp(taken[span].end, start, frame_end);

            ticks += end - start;

            AppendSpan(track, taken[span], gap);
        }

        calls += count;

        ExpireSpans(track, history_start);
    }

    last = Clock::GetDelta(0, ticks);
    last_calls = calls;

    average += (static_cast<double>(last.M_Ticks) - average) * kAverageWeight;

    if (last > peak)
    {
        peak = last;
    }
}

Timespan StatTimeline::GetLast() const
{
    return last;
}

Timespan StatTimeline::GetAverage() const
{
    return Timespan(static_cast<u64>(average));
}

Timespan StatTimeline::GetPeak() const
{
    return peak;
}

u32 StatTimeline::GetCalls() const
{
    return last_calls;
}

u32 StatTimeline::GetTrackCount() const
{
    return track_count;
}

Timespan StatTimeline::GetHistoryLength() const
{
    return kTimelineHistory;
}

u64 StatTimeline::GetHistoryStart() const
{
    return history_start;
}

u32 StatTimeline::GetSpanCount(u32 track) const
{
    return track < track_count ? tracks[track].history_count : 0;
}

StatTimeline::TimelineSpan StatTimeline::GetSpan(u32 track, u32 index) const
{
    const Track& read = tracks[track];

    return read.history[(read.history_first + index) % kTimelineHistoryCapacity];
}

std::span<StatGroup* const> Stats::GetGroups()
{
    return GroupRegistry();
}

std::span<StatBase* const> Stats::GetStats()
{
    return StatRegistry();
}

double Stats::GetLast(const StatBase& stat)
{
    switch (stat.GetType())
    {
        case StatType::Cycle:
            return static_cast<const StatCycle&>(stat).GetLast().ToMilliseconds();
        case StatType::Float:
            return static_cast<const StatFloat&>(stat).GetLast();
        case StatType::Counter:
            return static_cast<const StatCounter&>(stat).GetLast();
        case StatType::Timeline:
            return static_cast<const StatTimeline&>(stat).GetLast().ToMilliseconds();
        case StatType::Memory:
            return static_cast<double>(static_cast<const StatMemory&>(stat).GetLast());
        case StatType::Table:
        case StatType::ImageArray:
            break;
    }

    return 0.0;
}

double Stats::GetAverage(const StatBase& stat)
{
    switch (stat.GetType())
    {
        case StatType::Cycle:
            return static_cast<const StatCycle&>(stat).GetAverage().ToMilliseconds();
        case StatType::Float:
            return static_cast<const StatFloat&>(stat).GetAverage();
        case StatType::Counter:
            return static_cast<const StatCounter&>(stat).GetAverage();
        case StatType::Timeline:
            return static_cast<const StatTimeline&>(stat).GetAverage().ToMilliseconds();
        case StatType::Memory:
            return static_cast<const StatMemory&>(stat).GetAverage();
        case StatType::Table:
        case StatType::ImageArray:
            break;
    }

    return 0.0;
}

double Stats::GetPeak(const StatBase& stat)
{
    switch (stat.GetType())
    {
        case StatType::Cycle:
            return static_cast<const StatCycle&>(stat).GetPeak().ToMilliseconds();
        case StatType::Float:
            return static_cast<const StatFloat&>(stat).GetPeak();
        case StatType::Counter:
            return static_cast<const StatCounter&>(stat).GetPeak();
        case StatType::Timeline:
            return static_cast<const StatTimeline&>(stat).GetPeak().ToMilliseconds();
        case StatType::Memory:
            return static_cast<double>(static_cast<const StatMemory&>(stat).GetPeak());
        case StatType::Table:
        case StatType::ImageArray:
            break;
    }

    return 0.0;
}

u32 Stats::GetCalls(const StatBase& stat)
{
    switch (stat.GetType())
    {
        case StatType::Cycle:
            return static_cast<const StatCycle&>(stat).GetCalls();
        case StatType::Timeline:
            return static_cast<const StatTimeline&>(stat).GetCalls();
        case StatType::Table:
            return static_cast<const StatTable&>(stat).GetRowCount();
        case StatType::ImageArray:
            return static_cast<u32>(static_cast<const StatImageArray&>(stat).GetImages().size());
        default:
            return 0;
    }
}

const StatTable* Stats::GetTable(const StatBase& stat)
{
    return stat.GetType() == StatType::Table ? static_cast<const StatTable*>(&stat) : nullptr;
}

const StatImageArray* Stats::GetImageArray(const StatBase& stat)
{
    return stat.GetType() == StatType::ImageArray ? static_cast<const StatImageArray*>(&stat) : nullptr;
}

u32 Stats::GetTimelineTrackCount(const StatBase& stat)
{
    if (stat.GetType() != StatType::Timeline)
    {
        return 0;
    }

    return static_cast<const StatTimeline&>(stat).GetTrackCount();
}

double Stats::GetTimelineLength(const StatBase& stat)
{
    if (stat.GetType() != StatType::Timeline)
    {
        return 0.0;
    }

    return static_cast<const StatTimeline&>(stat).GetHistoryLength().ToMilliseconds();
}

u32 Stats::GetTimelineSpans(const StatBase& stat, u32 track, float* spans, u32 capacity)
{
    if (stat.GetType() != StatType::Timeline)
    {
        return 0;
    }

    const StatTimeline& timeline = static_cast<const StatTimeline&>(stat);
    const u64 history_start = timeline.GetHistoryStart();
    const u32 count = Math::Min(capacity, timeline.GetSpanCount(track));

    for (u32 index = 0; index < count; ++index)
    {
        const StatTimeline::TimelineSpan span = timeline.GetSpan(track, index);
        const u64 start = Math::Max(span.start, history_start);
        const u64 end = Math::Max(span.end, start);

        spans[index * 2] = static_cast<float>(Clock::GetDelta(history_start, start).ToMilliseconds());
        spans[index * 2 + 1] = static_cast<float>(Clock::GetDelta(history_start, end).ToMilliseconds());
    }

    return count;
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
