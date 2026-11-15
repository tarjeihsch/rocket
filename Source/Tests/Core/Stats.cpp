// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <string_view>

#include <Stats.h>

DECLARE_STAT_GROUP(Test, "Test");

static constexpr StatColumn ItemColumns[] =
{
    { "Name", StatColumnType::Text },
    { "Size", StatColumnType::Bytes },
    { "Count", StatColumnType::Integer },
};

static constexpr const char* ItemNames[] = { "alpha", "beta", "gamma" };

static u32 s_fill_rows = 2;
static u32 s_fills = 0;

static void FillItems(StatTableWriter& writer)
{
    ++s_fills;

    for (u32 row = 0; row < s_fill_rows; ++row)
    {
        writer.Text(ItemNames[row]);
        writer.Number(1024.0 * (row + 1));
        writer.Number(row + 1);
        writer.EndRow();
    }
}

DECLARE_TABLE_STAT(Items, "Items", Test, ItemColumns, FillItems);

static void TestTable()
{
    assert(Stat_Items.GetType() == StatType::Table);
    assert(Stat_Items.GetColumns().size() == 3);
    assert(std::string_view(Stat_Items.GetColumns()[1].name) == "Size");
    assert(Stat_Items.GetColumns()[1].type == StatColumnType::Bytes);
    assert(Stats::GetTable(Stat_Items) == &Stat_Items);
    assert(Stat_Items.GetRowCount() == 0);

    // A group that is off is not asked to fill, and holds no rows.
    Stats::EndFrame();
    assert(s_fills == 0);
    assert(Stat_Items.GetRowCount() == 0);
    assert(std::string_view(Stat_Items.GetText(0, 0)).empty());

    // The group is turned on by its variable, which the end of the frame takes up.
    assert(CVarBase::Find("stats_Test") == &CVar_Test);
    CVar_Test.Set(true);
    Stats::EndFrame();
    assert(s_fills == 1);
    assert(Stat_Items.GetRowCount() == 2);
    assert(std::string_view(Stat_Items.GetText(0, 0)) == "alpha");
    assert(std::string_view(Stat_Items.GetText(1, 0)) == "beta");
    assert(Stat_Items.GetNumber(0, 1) == 1024.0);
    assert(Stat_Items.GetNumber(1, 1) == 2048.0);
    assert(Stat_Items.GetNumber(1, 2) == 2.0);

    // A cell of the other kind, or one that is not there, reads as nothing.
    assert(Stat_Items.GetNumber(0, 0) == 0.0);
    assert(std::string_view(Stat_Items.GetText(0, 1)).empty());
    assert(std::string_view(Stat_Items.GetText(2, 0)).empty());
    assert(Stat_Items.GetNumber(2, 1) == 0.0);
    assert(Stat_Items.GetNumber(0, 3) == 0.0);

    // A table has no values, and its calls are its rows.
    assert(Stats::GetLast(Stat_Items) == 0.0);
    assert(Stats::GetAverage(Stat_Items) == 0.0);
    assert(Stats::GetPeak(Stat_Items) == 0.0);
    assert(Stats::GetCalls(Stat_Items) == 2);

    // The rows of a frame replace those of the one before.
    Stats::EndFrame();
    assert(s_fills == 2);
    assert(Stat_Items.GetRowCount() == 2);
    assert(std::string_view(Stat_Items.GetText(0, 0)) == "alpha");

    s_fill_rows = 3;
    Stats::EndFrame();
    assert(Stat_Items.GetRowCount() == 3);
    assert(std::string_view(Stat_Items.GetText(2, 0)) == "gamma");
    assert(Stat_Items.GetNumber(2, 2) == 3.0);

    s_fill_rows = 1;
    Stats::EndFrame();
    assert(Stat_Items.GetRowCount() == 1);
    assert(std::string_view(Stat_Items.GetText(1, 0)).empty());
    assert(Stat_Items.GetNumber(1, 1) == 0.0);

    // Turning the group off empties the table, and stops the fill.
    CVar_Test.Set(false);
    Stats::EndFrame();
    assert(s_fills == 5);
    assert(Stat_Items.GetRowCount() == 0);
    assert(Stats::GetCalls(Stat_Items) == 0);

    Stats::EndFrame();
    assert(s_fills == 5);
}

int main()
{
    TestTable();
}
