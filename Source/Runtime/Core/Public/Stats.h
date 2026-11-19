#pragma once

#include <CoreTypes.h>

#include <array>
#include <atomic>
#include <span>
#include <string_view>
#include <vector>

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
//   DECLARE_TIMELINE_STAT(Islands, "Islands", Physics);
//   DECLARE_MEMORY_STAT(Shapes, "Shapes", Physics);
//   DECLARE_TABLE_STAT(Bodies, "Bodies", Physics, BodyColumns, FillBodies);
//   DECLARE_IMAGE_ARRAY_STAT(GBuffer, "GBuffer", Rendering, GBufferImages);
//
//   SCOPE_CYCLE_COUNTER(Step);
//   SET_FLOAT_STAT(Accumulator, 3.5f);
//   ADD_COUNTER_STAT(Events, 4);
//   SCOPE_TIMELINE_COUNTER(Islands, track);
//   ADD_MEMORY_STAT(Shapes, sizeof(Shape));
//
// A table stat is a list of rows the group fills at the end of each frame, while it
// is shown: FillBodies(StatTableWriter&) writes the cells of a row left to right, one
// column of BodyColumns each, with Text or Number, and ends the row with EndRow.
//
// An image array stat names textures of the render graph, which the graphics module
// draws into thumbnails at the end of each frame while the group is shown, for an
// overlay to show: GBufferImages is a list of StatImage.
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
    Counter,
    Timeline,
    Memory,
    Table,
    ImageArray,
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

// Bytes held, which carry over from frame to frame. Set takes the amount as a whole, and records
// only while the group is shown. Add changes it, and records always, so an amount kept by its
// changes is right whenever the group is turned on.
class StatMemory final : public StatBase
{
public:
    StatMemory(const char* name, StatGroup& group)
        : StatBase(name, group, StatType::Memory)
    {
    }

    void Set(i64 bytes) { value.store(bytes, std::memory_order_relaxed); }
    void Add(i64 bytes) { value.fetch_add(bytes, std::memory_order_relaxed); }

    void EndFrame() override;

    i64 GetLast() const { return last; }
    double GetAverage() const { return average; }
    i64 GetPeak() const { return peak; }

private:
    std::atomic<i64> value = 0;

    i64 last = 0;
    double average = 0.0;
    i64 peak = 0;
};

// When the scopes ran over the last kTimelineHistory, on a track per thread. A track
// is written by one thread only. The frame values are the span time of the last
// frame, summed over every track.
class StatTimeline final : public StatBase
{
public:
    static constexpr u32 kMaxTimelineTracks = 32;

    // The spans a track holds between two frame ends. A track that records more
    // keeps its newest.
    static constexpr u32 kTimelineSpanCapacity = 256;

    // Spans closer than kTimelineHistory / kTimelineHistoryCapacity are kept as one,
    // which keeps a track's history within its capacity.
    static constexpr Timespan kTimelineHistory = Timespan::FromSeconds(1);
    static constexpr u32 kTimelineHistoryCapacity = 1024;

    // In Clock ticks.
    struct TimelineSpan
    {
        u64 start = 0;
        u64 end = 0;
    };

    StatTimeline(const char* name, StatGroup& group);

    void Add(u32 track, u64 start, u64 end);
    void EndFrame() override;

    // The tracks it shows, set on the main thread by whoever owns them. A span on a
    // track past the count is recorded but not shown.
    void SetTrackCount(u32 count);

    Timespan GetLast() const;
    Timespan GetAverage() const;
    Timespan GetPeak() const;
    u32 GetCalls() const;
    u32 GetTrackCount() const;

    Timespan GetHistoryLength() const;
    u64 GetHistoryStart() const;

    // Oldest first.
    u32 GetSpanCount(u32 track) const;
    TimelineSpan GetSpan(u32 track, u32 index) const;

private:
    // Atomic, as the frame end may read a slot its thread is writing again, which
    // it then drops.
    struct Slot
    {
        std::atomic<u64> start = 0;
        std::atomic<u64> end = 0;
    };

    struct Track
    {
        // Written by the track's thread. head counts the spans written and indexes
        // the ring modulo its capacity, and read counts the ones the frame end took.
        std::array<Slot, kTimelineSpanCapacity> ring;
        std::atomic<u32> head = 0;
        u32 read = 0;

        // Main thread only. The oldest span is at history_first, and the spans wrap
        // around the array.
        std::array<TimelineSpan, kTimelineHistoryCapacity> history;
        u32 history_first = 0;
        u32 history_count = 0;
    };

    static u32 TakeSpans(Track& track, TimelineSpan* spans);
    static void AppendSpan(Track& track, const TimelineSpan& span, u64 gap);
    static void ExpireSpans(Track& track, u64 start);

    std::array<Track, kMaxTimelineTracks> tracks;

    u64 frame_start = 0;
    u64 frame_end = 0;
    u64 history_start = 0;

    Timespan last;
    double average = 0.0;
    Timespan peak;
    u32 last_calls = 0;
    u32 track_count = 0;
};

enum class StatColumnType : u8
{
    Text,
    Integer,
    Bytes,
    Duration
};

struct StatColumn
{
    const char* name;
    StatColumnType type;
};

class StatTableWriter
{
public:
    explicit StatTableWriter(std::span<const StatColumn> columns);

    void Text(std::string_view text);
    void Number(double number);
    void EndRow();

private:
    friend class StatTable;

    struct Cell
    {
        double number = 0.0;
        u32 text = 0;
    };

    void Clear();
    bool Expects(bool text) const;
    const Cell* Find(u32 row, u32 column) const;

    std::span<const StatColumn> columns;
    std::vector<Cell> cells;

    // The first string is empty, and is the text of every number cell.
    std::vector<char> characters;
    u32 row_count = 0;
};

class StatTable final : public StatBase
{
public:
    using FillFunction = void (*)(StatTableWriter& writer);

    StatTable(const char* name, StatGroup& group, std::span<const StatColumn> columns, FillFunction fill)
        : StatBase(name, group, StatType::Table), columns(columns), fill(fill), writer(columns)
    {
    }

    void EndFrame() override;

    std::span<const StatColumn> GetColumns() const { return columns; }
    u32 GetRowCount() const { return writer.row_count; }

    // The text is valid until the next EndFrame.
    double GetNumber(u32 row, u32 column) const;
    const char* GetText(u32 row, u32 column) const;

private:
    std::span<const StatColumn> columns;
    FillFunction fill;
    StatTableWriter writer;
};

// How a thumbnail shows the texels of its image. Color takes them as a linear color,
// and shows red, green and blue. The others show data as it is: Signed maps -1 to 1
// onto black to white, per channel, and Red shows red as grey. Matches
// StatThumbnail.comp.hlsl.
enum class StatImageView : u8
{
    Color,
    Signed,
    Red
};

struct StatImage
{
    const char* name;

    // The name of the texture in the render graph.
    const char* texture;

    StatImageView view;

    // The name of a texture whose red is 0 where nothing was drawn, as a reversed depth
    // buffer, or none. The thumbnail shows a checkerboard there, as the image holds
    // whatever an earlier frame left.
    const char* mask = nullptr;
};

class StatImageArray final : public StatBase
{
public:
    // The texture a thumbnail is shown with, under the key FindTexture takes, and its
    // size. All are 0 until the graphics module has drawn it.
    struct Thumbnail
    {
        u64 texture = 0;
        u32 width = 0;
        u32 height = 0;
    };

    StatImageArray(const char* name, StatGroup& group, std::span<const StatImage> images)
        : StatBase(name, group, StatType::ImageArray), images(images), thumbnails(images.size())
    {
    }

    // Forgets the thumbnails while the group is hidden, so it does not show old ones
    // when it is turned on again.
    void EndFrame() override;

    std::span<const StatImage> GetImages() const { return images; }

    // Set by the graphics module, on the thread that runs the frames.
    const Thumbnail& GetThumbnail(u32 index) const { return thumbnails[index]; }
    void SetThumbnail(u32 index, const Thumbnail& thumbnail) { thumbnails[index] = thumbnail; }

private:
    std::span<const StatImage> images;
    std::vector<Thumbnail> thumbnails;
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

// Records the scope it lives in on a track of a timeline, unless its group is
// hidden or the track is past the last.
class StatTimelineScope
{
public:
    StatTimelineScope(StatTimeline& stat, u32 track)
        : stat(stat.GetGroup().IsEnabled() && track < StatTimeline::kMaxTimelineTracks ? &stat : nullptr), track(track)
    {
        if (this->stat != nullptr)
        {
            start = Clock::GetTicks();
        }
    }

    ~StatTimelineScope()
    {
        if (stat != nullptr)
        {
            stat->Add(track, start, Clock::GetTicks());
        }
    }

    StatTimelineScope(const StatTimelineScope&) = delete;
    StatTimelineScope& operator=(const StatTimelineScope&) = delete;

private:
    StatTimeline* stat;
    u32 track;
    u64 start = 0;
};

namespace Stats
{
    // Registration order, for the overlay.
    std::span<StatGroup* const> GetGroups();
    std::span<StatBase* const> GetStats();

    // The values of a stat as numbers, for a reader that does not know its type. A cycle's
    // times are in milliseconds, and a counter's last and peak are whole numbers. Calls is the
    // count of a cycle's last frame, and 0 for the other types. A timeline's times are its
    // span time in milliseconds, and its calls are its spans. A memory stat's values are bytes. A
    // table has no values, and its calls are its rows. An image array has no values, and its
    // calls are its images.
    double GetLast(const StatBase& stat);
    double GetAverage(const StatBase& stat);
    double GetPeak(const StatBase& stat);
    u32 GetCalls(const StatBase& stat);

    // The history of a timeline: its tracks, its length in milliseconds, and the spans of a
    // track, oldest first, as pairs of start and end in milliseconds from the history's start.
    // Writes at most capacity pairs and returns how many it wrote. 0 for another type.
    u32 GetTimelineTrackCount(const StatBase& stat);
    double GetTimelineLength(const StatBase& stat);
    u32 GetTimelineSpans(const StatBase& stat, u32 track, float* spans, u32 capacity);

    const StatTable* GetTable(const StatBase& stat);
    const StatImageArray* GetImageArray(const StatBase& stat);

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
#define DECLARE_TIMELINE_STAT(Name, DisplayName, Group) static StatTimeline Stat_##Name(DisplayName, StatGroup_##Group)
#define DECLARE_MEMORY_STAT(Name, DisplayName, Group) static StatMemory Stat_##Name(DisplayName, StatGroup_##Group)
#define DECLARE_TABLE_STAT(Name, DisplayName, Group, Columns, Fill) static StatTable Stat_##Name(DisplayName, StatGroup_##Group, Columns, Fill)
#define DECLARE_IMAGE_ARRAY_STAT(Name, DisplayName, Group, Images) static StatImageArray Stat_##Name(DisplayName, StatGroup_##Group, Images)

#define SCOPE_CYCLE_COUNTER(Name) StatCycleScope STATS_CONCAT(StatScope_, __LINE__)(Stat_##Name)
#define SCOPE_TIMELINE_COUNTER(Name, Track) StatTimelineScope STATS_CONCAT(StatScope_, __LINE__)(Stat_##Name, Track)
#define SET_TIMELINE_TRACK_COUNT(Name, Count) Stat_##Name.SetTrackCount(Count)
#define SET_FLOAT_STAT(Name, Value) do { if (Stat_##Name.GetGroup().IsEnabled()) { Stat_##Name.Set(Value); } } while (0)
#define ADD_COUNTER_STAT(Name, Amount) do { if (Stat_##Name.GetGroup().IsEnabled()) { Stat_##Name.Add(Amount); } } while (0)
#define SET_MEMORY_STAT(Name, Bytes) do { if (Stat_##Name.GetGroup().IsEnabled()) { Stat_##Name.Set(static_cast<i64>(Bytes)); } } while (0)
#define ADD_MEMORY_STAT(Name, Bytes) Stat_##Name.Add(static_cast<i64>(Bytes))

#else

#define DECLARE_STAT_GROUP(Name, DisplayName) static_assert(true)
#define DECLARE_STAT_GROUP_EXTERN(Name) static_assert(true)

#define DECLARE_CYCLE_STAT(Name, DisplayName, Group) static_assert(true)
#define DECLARE_FLOAT_STAT(Name, DisplayName, Group) static_assert(true)
#define DECLARE_COUNTER_STAT(Name, DisplayName, Group) static_assert(true)
#define DECLARE_TIMELINE_STAT(Name, DisplayName, Group) static_assert(true)
#define DECLARE_MEMORY_STAT(Name, DisplayName, Group) static_assert(true)
#define DECLARE_TABLE_STAT(Name, DisplayName, Group, Columns, Fill) static_assert(true)
#define DECLARE_IMAGE_ARRAY_STAT(Name, DisplayName, Group, Images) static_assert(true)

#define SCOPE_CYCLE_COUNTER(Name) ((void)0)
#define SCOPE_TIMELINE_COUNTER(Name, Track) ((void)0)
#define SET_TIMELINE_TRACK_COUNT(Name, Count) ((void)0)
#define SET_FLOAT_STAT(Name, Value) ((void)0)
#define ADD_COUNTER_STAT(Name, Amount) ((void)0)
#define SET_MEMORY_STAT(Name, Bytes) ((void)0)
#define ADD_MEMORY_STAT(Name, Bytes) ((void)0)

#endif
