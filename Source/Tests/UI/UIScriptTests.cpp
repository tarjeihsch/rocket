// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include <Utils/File.h>

#include <Archive.h>
#include <Asset.h>
#include <CommandLine.h>
#include <CoreModule.h>
#include <Hash.h>
#include <Log.h>
#include <Module.h>
#include <UI/UI.h>
#include <UI/UIGlobals.h>
#include <VM.h>

// Everything that was logged, to see that no ensure failed. A failed ensure only logs in a
// release build.
static std::string g_log;

static void CaptureLog(Log::Level level, const char* message)
{
    g_log += message;
    std::fputs(message, level == Log::Level::Info ? stdout : stderr);
}

// 'MNFT' read as a little-endian u32, as AssetManager mounts it.
static constexpr u32 ManifestMagic = 0x54464E4Du;
static constexpr u32 ManifestVersion = 1;

static std::filesystem::path s_asset_dir;

// Cooks the manifest the way ManifestEncoder.py does.
static void WriteManifest(std::vector<std::string> paths)
{
    std::vector<u8> data;
    MemoryWriter writer(data);

    u32 magic = ManifestMagic;
    u32 version = ManifestVersion;
    u32 count = static_cast<u32>(paths.size());
    writer << magic << version << count;

    for (std::string& path : paths)
    {
        AssetId id = HashName(path);
        writer << id << path;
    }

    SaveFile((s_asset_dir / "Assets.manifest").string().c_str(), data);
}

static const UIId Seed = HashName("UI");

// Starts a frame as TickUINewFrame does, which the test cannot run with the rest of the
// frame: the end of it lays out against the viewport.
static void BeginFrame()
{
    UIContext& context = g_ui_context;

    ++context.frame;
    context.roots.clear();
    context.world_roots.clear();
    context.id_stack.Clear();
    context.id_stack.Push(Seed);
}

// Every Begin a script made was closed by its End.
static void CheckBalanced()
{
    assert(g_ui_context.parent_stack.Size() == 0 && g_ui_context.id_stack.Size() == 1);
}

static bool HasText(std::string_view text)
{
    for (const auto& [id, node] : g_ui_context.elements)
    {
        if (node.has_text && node.text == text)
        {
            return true;
        }
    }

    return false;
}

// What the script gives a layout is what the element has, and what it leaves out is what C++
// starts from.
static void CheckLayout()
{
    BeginFrame();

    assert(VM::RunString(R"(
        local ui = require('ui')

        assert(ui.Sizing.Fixed == 2 and ui.Direction.Row == 0 and ui.Overflow.Scroll == 2)

        ui.BeginPanel('set', {
            position = ui.Position.Absolute,
            width = { sizing = ui.Sizing.Fixed, value = 200 },
            direction = ui.Direction.Row,
            justify = ui.Justify.SpaceBetween,
            align = ui.Align.End,
            anchor = { x = 0.5, y = 1 },
            padding = { x = 1, y = 2, z = 3, w = 4 },
            gap = 5,
            overflow = ui.Overflow.Clip,
        })
        ui.EndPanel()

        ui.BeginPanel('default')
        ui.EndPanel()

        -- A member the layout does not have is an error of the script, and declares nothing.
        assert(not pcall(ui.BeginPanel, 'bad', { wdth = { value = 1 } }))
    )", "=layout"));

    CheckBalanced();

    const UILayout& set = g_ui_context.elements.at(HashName("set", Seed)).layout;

    assert(set.position == UIPosition::Absolute);
    assert(set.width.sizing == UISizing::Fixed && set.width.value == 200.0f && set.height.sizing == UISizing::Fit);
    assert(set.direction == UIDirection::Row && set.justify == UIJustify::SpaceBetween && set.align == UIAlign::End);
    assert(set.anchor.x == 0.5f && set.anchor.y == 1.0f);
    assert(set.padding.x == 1.0f && set.padding.y == 2.0f && set.padding.z == 3.0f && set.padding.w == 4.0f);
    assert(set.gap == 5.0f && set.overflow == UIOverflow::Clip);

    const UILayout& unset = g_ui_context.elements.at(HashName("default", Seed)).layout;

    assert(unset.position == UIPosition::Relative && unset.direction == UIDirection::Column);
    assert(unset.width.sizing == UISizing::Fit && unset.padding.x == 0.0f && unset.gap == 0.0f && unset.overflow == UIOverflow::Visible);

    assert(!g_ui_context.elements.contains(HashName("bad", Seed)));
}

// SetNextSize sizes the next container once, from what the script gives and not from what it
// gave before.
static void CheckNextSize()
{
    BeginFrame();

    assert(VM::RunString(R"(
        local ui = require('ui')

        ui.SetNextSize({ sizing = ui.Sizing.Fixed, value = 120 }, { sizing = ui.Sizing.Grow, value = 1 })
        ui.BeginPanel('first')
        ui.EndPanel()

        ui.SetNextSize({ sizing = ui.Sizing.Percent, value = 0.5 }, {})
        ui.BeginPanel('second')
        ui.EndPanel()

        ui.BeginPanel('third')
        ui.EndPanel()
    )", "=size"));

    CheckBalanced();

    const UILayout& first = g_ui_context.elements.at(HashName("first", Seed)).layout;
    const UILayout& second = g_ui_context.elements.at(HashName("second", Seed)).layout;
    const UILayout& third = g_ui_context.elements.at(HashName("third", Seed)).layout;

    assert(first.width.sizing == UISizing::Fixed && first.width.value == 120.0f);
    assert(first.height.sizing == UISizing::Grow && first.height.value == 1.0f);
    assert(second.width.sizing == UISizing::Percent && second.width.value == 0.5f);
    assert(second.height.sizing == UISizing::Fit && second.height.value == 0.0f);
    assert(third.width.sizing == UISizing::Fit);
}

// The widgets give back what they were given when nothing was done to them, and the
// containers close, in two frames as a game declares them.
static void CheckWidgets()
{
    // A node that was open before the script reaches it.
    const UIId window = HashName("Window", Seed);
    g_ui_context.open_tree_nodes.insert(HashName("Open", window));

    for (int frame = 0; frame < 2; ++frame)
    {
        BeginFrame();

        assert(VM::RunString(R"(
            local ui = require('ui')

            local visible, open = ui.BeginWindow('Window', true)
            assert(visible and open == true)

            ui.BeginRow()
            assert(ui.Button('Go') == false)
            local changed, checked = ui.Checkbox('Check', true)
            assert(changed == false and checked == true)
            ui.EndRow()

            ui.BeginColumn()
            local changed, value = ui.SliderFloat('Slide', 0.5, 0, 1)
            assert(changed == false and value == 0.5)
            ui.EndColumn()

            local changed, name = ui.InputText('Name', 'abc')
            assert(changed == false and name == 'abc')

            -- A text longer than the field holds is cut to it.
            local _, long = ui.InputText('Long', string.rep('x', 1000))
            assert(#long == 255)

            ui.BeginScrollView('Scroll', 100)
            ui.Text('%d items, %s', 3, 'ok')
            ui.EndScrollView()

            assert(ui.TreeNode('Closed') == false)

            if ui.TreeNode('Open') then
                ui.ProgressBar(0.5)
                ui.ProgressBar(0.25, 'quarter')
                ui.EndTreeNode()
            end

            ui.Image(0, 16, 24)

            -- The same label names two widgets in two scopes.
            ui.PushID('a')
            ui.Button('same')
            ui.PopID()
            ui.PushID(7)
            ui.Button('same')
            ui.PopID()

            ui.EndWindow()

            -- A window that is not open is not declared open, and is closed all the same.
            local visible, open = ui.BeginWindow('Hidden', false)
            assert(visible == false and open == false)
            ui.EndWindow()

            assert(ui.BeginWindow('Plain') == true)
            ui.EndWindow()
        )", "=widgets"));

        CheckBalanced();
    }

    assert(HasText("3 items, ok") && HasText("50%") && HasText("quarter") && HasText("- Open") && HasText("+ Closed"));
    assert(HasText("abc") && HasText("0.500") && HasText("Go"));

    bool image = false;

    for (const auto& [id, node] : g_ui_context.elements)
    {
        if (node.has_image)
        {
            image = true;
            assert(node.layout.width.value == 16.0f && node.layout.height.value == 24.0f);
        }
    }

    assert(image);
}

// A panel in the level is a root of the level, with the transform of the script turned over.
static void CheckWorldPanel()
{
    BeginFrame();

    assert(VM::RunString(R"(
        local ui = require('ui')

        ui.BeginWorldPanel('world', {
            2, 0, 0, 0,
            0, 3, 0, 0,
            0, 0, 4, 0,
            0, 0, 0, 1,
        }, { width = { sizing = ui.Sizing.Fixed, value = 10 } })
        ui.Text('in the level')
        ui.EndPanel()
    )", "=world"));

    CheckBalanced();

    assert(g_ui_context.world_roots.size() == 1 && g_ui_context.roots.empty());

    const Matrix4x4f& transform = g_ui_context.world_roots[0].transform;

    assert(transform.Data[0][0] == 2.0f && transform.Data[1][1] == -3.0f && transform.Data[2][2] == 4.0f && transform.Data[3][3] == 1.0f);
    assert(g_ui_context.world_roots[0].node->layout.width.value == 10.0f);
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    s_asset_dir = CommandLine::GetProgramPath().parent_path() / "Assets";

    // The asset manager mounts the manifest at start, and the test cooks an empty one.
    std::filesystem::create_directories(s_asset_dir);
    WriteManifest({});

    Log::SetSink(CaptureLog);

    // The UI comes up before the VM, and registers its ui module with a VM that has not started.
    Module::Register(GetCoreModule());
    Module::Register(GetAssetModule());
    Module::Register(GetUIModule());
    Module::Register(GetVMModule());

    CheckLayout();
    CheckNextSize();
    CheckWidgets();
    CheckWorldPanel();

    Module::Unregister(GetVMModule());
    Module::Unregister(GetUIModule());
    Module::Unregister(GetAssetModule());
    Module::Unregister(GetCoreModule());

    assert(g_log.find("[Ensure]") == std::string::npos);

    std::filesystem::remove_all(s_asset_dir);

    return 0;
}
