// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <string_view>

#include <CoreModule.h>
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

static constexpr StatImage TargetImages[] =
{
    { "Normal", "GBufferNormal", StatImageView::Signed },
    { "AO", "Ao", StatImageView::Red, "SceneDepth" },
};

DECLARE_IMAGE_ARRAY_STAT(Targets, "Targets", Test, TargetImages);

static void TestImageArray()
{
    assert(Stat_Targets.GetType() == StatType::ImageArray);
    assert(Stats::GetImageArray(Stat_Targets) == &Stat_Targets);
    assert(Stats::GetImageArray(Stat_Items) == nullptr);
    assert(Stats::GetTable(Stat_Targets) == nullptr);
    assert(Stat_Targets.GetImages().size() == 2);
    assert(std::string_view(Stat_Targets.GetImages()[1].texture) == "Ao");
    assert(Stat_Targets.GetImages()[1].view == StatImageView::Red);
    assert(std::string_view(Stat_Targets.GetImages()[1].mask) == "SceneDepth");
    assert(Stat_Targets.GetImages()[0].mask == nullptr);

    // An image array has no values, and its calls are its images.
    assert(Stats::GetLast(Stat_Targets) == 0.0);
    assert(Stats::GetPeak(Stat_Targets) == 0.0);
    assert(Stats::GetCalls(Stat_Targets) == 2);

    // No thumbnail has arrived yet.
    assert(Stat_Targets.GetThumbnail(0).texture == 0);
    assert(Stat_Targets.GetThumbnail(0).width == 0);

    // The graphics module gives a thumbnail while the group is shown, which stays from frame
    // to frame.
    CVar_Test.Set(true);
    Stats::EndFrame();
    Stat_Targets.SetThumbnail(1, { 42, 320, 180 });
    Stats::EndFrame();
    assert(Stat_Targets.GetThumbnail(1).texture == 42);
    assert(Stat_Targets.GetThumbnail(1).width == 320);
    assert(Stat_Targets.GetThumbnail(1).height == 180);
    assert(Stat_Targets.GetThumbnail(0).texture == 0);

    // The bridge reads the same, and nothing for an image that is not there or another type.
    u32 width = 0;
    u32 height = 0;
    assert(Stats_GetImageCount(&Stat_Targets) == 2);
    assert(std::string_view(Stats_GetImageName(&Stat_Targets, 0)) == "Normal");
    assert(std::string_view(Stats_GetImageName(&Stat_Targets, 2)).empty());
    assert(Stats_GetImageTexture(&Stat_Targets, 1) == 42);
    Stats_GetImageSize(&Stat_Targets, 1, &width, &height);
    assert(width == 320 && height == 180);
    Stats_GetImageSize(&Stat_Targets, 2, &width, &height);
    assert(width == 0 && height == 0);
    assert(Stats_GetImageCount(&Stat_Items) == 0);
    assert(Stats_GetImageTexture(&Stat_Items, 0) == 0);

    // Turning the group off forgets the thumbnails, so it does not show old ones when it is
    // turned on again.
    CVar_Test.Set(false);
    Stats::EndFrame();
    assert(Stat_Targets.GetThumbnail(1).texture == 0);
    assert(Stat_Targets.GetThumbnail(1).width == 0);
}

int main()
{
    TestTable();
    TestImageArray();
}
