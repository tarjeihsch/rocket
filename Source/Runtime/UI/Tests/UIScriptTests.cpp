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
#include <UI.h>
#include <UIGlobals.h>
#include <VM.h>

// Everything that was logged, to see that no ensure failed. A failed ensure only logs in a
// release build.
static std::string g_log;

static void CaptureLog(Log::Level level, const char* message)
{
    g_log += message;
    std::fputs(message, level == Log::Level::Info ? stdout : stderr);
}

static std::filesystem::path s_asset_dir;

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

        assert(Sizing.Fixed == 2 and Direction.Row == 0 and Overflow.Scroll == 2)

        BeginPanel('set', {
            position = Position.Absolute,
            width = { sizing = Sizing.Fixed, value = 200 },
            direction = Direction.Row,
            justify = Justify.SpaceBetween,
            align = Align.End,
            anchor = { x = 0.5, y = 1 },
            padding = { x = 1, y = 2, z = 3, w = 4 },
            gap = 5,
            overflow = Overflow.Clip,
        })
        EndPanel()

        BeginPanel('default')
        EndPanel()

        -- A member the layout does not have is an error of the script, and declares nothing.
        assert(not pcall(BeginPanel, 'bad', { wdth = { value = 1 } }))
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

        SetNextSize({ sizing = Sizing.Fixed, value = 120 }, { sizing = Sizing.Grow, value = 1 })
        BeginPanel('first')
        EndPanel()

        SetNextSize({ sizing = Sizing.Percent, value = 0.5 }, {})
        BeginPanel('second')
        EndPanel()

        BeginPanel('third')
        EndPanel()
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

            local visible, open = BeginWindow('Window', true)
            assert(visible and open == true)

            BeginRow()
            assert(UIButton('Go') == false)
            local changed, checked = Checkbox('Check', true)
            assert(changed == false and checked == true)
            EndRow()

            BeginColumn()
            local changed, value = SliderFloat('Slide', 0.5, 0, 1)
            assert(changed == false and value == 0.5)
            EndColumn()

            local changed, name = InputText('Name', 'abc')
            assert(changed == false and name == 'abc')

            -- A text longer than the field holds is cut to it.
            local _, long = InputText('Long', string.rep('x', 1000))
            assert(#long == 255)

            BeginScrollView('Scroll', 100)
            Text('%d items, %s', 3, 'ok')
            EndScrollView()

            assert(TreeNode('Closed') == false)

            if TreeNode('Open') then
                ProgressBar(0.5)
                ProgressBar(0.25, 'quarter')
                EndTreeNode()
            end

            Image(0, 16, 24)

            -- A sheet that is not loaded draws nothing.
            assert(Sprite(0, 'missing', 16) == false and Sprite(0, 'missing') == false)

            -- The same label names two widgets in two scopes.
            PushID('a')
            UIButton('same')
            PopID()
            PushID(7)
            UIButton('same')
            PopID()

            EndWindow()

            -- A window that is not open is not declared open, and is closed all the same.
            local visible, open = BeginWindow('Hidden', false)
            assert(visible == false and open == false)
            EndWindow()

            assert(BeginWindow('Plain') == true)
            EndWindow()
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

        BeginWorldPanel('world', {
            2, 0, 0, 0,
            0, 3, 0, 0,
            0, 0, 4, 0,
            0, 0, 0, 1,
        }, { width = { sizing = Sizing.Fixed, value = 10 } })
        Text('in the level')
        EndPanel()

        SetWorldView({
            1, 0, 0, 0,
            0, 2, 0, 0,
            0, 0, 3, 0,
            4, 5, 6, 1,
        })
    )", "=world"));

    CheckBalanced();

    assert(g_ui_context.world_roots.size() == 1 && g_ui_context.roots.empty());
    assert(g_ui_context.has_world_view && !g_ui_context.world_depth.IsValid());
    assert(g_ui_context.world_view_projection.Data[0][0] == 1.0f && g_ui_context.world_view_projection.Data[1][1] == 2.0f
        && g_ui_context.world_view_projection.Data[2][2] == 3.0f && g_ui_context.world_view_projection.Data[3][0] == 4.0f
        && g_ui_context.world_view_projection.Data[3][1] == 5.0f && g_ui_context.world_view_projection.Data[3][2] == 6.0f);

    const Matrix4x4f& transform = g_ui_context.world_roots[0].transform;

    assert(transform.Data[0][0] == 2.0f && transform.Data[1][1] == -3.0f && transform.Data[2][2] == 4.0f && transform.Data[3][3] == 1.0f);
    assert(g_ui_context.world_roots[0].node->layout.width.value == 10.0f);
}

// An overlay is a root above every window that takes the mouse, and ClearActive ends the edit of
// a text field.
static void CheckOverlay()
{
    BeginFrame();

    assert(VM::RunString(R"(

        BeginOverlay('over', { width = { sizing = Sizing.Fixed, value = 10 } })
        Text('on top')
        EndPanel()

        assert(GetTextHeight() == 0 and MeasureText('x') == 0)
    )", "=overlay"));

    CheckBalanced();

    const UINode& overlay = g_ui_context.elements.at(HashName("over", Seed));

    assert(overlay.layer == UIOverlayLayer && overlay.interactive && overlay.parent == nullptr);
    assert(g_ui_context.roots.size() == 1 && g_ui_context.roots[0] == &overlay);

    g_ui_context.active = HashName("field", Seed);
    assert(VM::RunString("ClearActive()", "=clear"));
    assert(g_ui_context.active == InvalidUIId);
}

// Each variable of the theme has a function that sets it and gives back the value it replaced.
static void CheckTheme()
{
    const UITheme saved = g_ui_theme;

    g_ui_theme.font = 11;
    assert(VM::RunString("assert(SetFont(12) == 11ULL)", "=font"));
    assert(g_ui_theme.font == 12);

    g_ui_theme.font_size = 1.0f;
    assert(VM::RunString("assert(SetFontSize(11) == 1)", "=font_size"));
    assert(g_ui_theme.font_size == 11.0f);

    g_ui_theme.border_radius = 2.0f;
    assert(VM::RunString("assert(SetBorderRadius(12) == 2)", "=border_radius"));
    assert(g_ui_theme.border_radius == 12.0f);

    g_ui_theme.border_width = 3.0f;
    assert(VM::RunString("assert(SetBorderWidth(13) == 3)", "=border_width"));
    assert(g_ui_theme.border_width == 13.0f);

    g_ui_theme.spacing = 4.0f;
    assert(VM::RunString("assert(SetSpacing(14) == 4)", "=spacing"));
    assert(g_ui_theme.spacing == 14.0f);

    g_ui_theme.indent = 5.0f;
    assert(VM::RunString("assert(SetIndent(15) == 5)", "=indent"));
    assert(g_ui_theme.indent == 15.0f);

    g_ui_theme.item_width = 6.0f;
    assert(VM::RunString("assert(SetItemWidth(16) == 6)", "=item_width"));
    assert(g_ui_theme.item_width == 16.0f);

    g_ui_theme.scroll_speed = 7.0f;
    assert(VM::RunString("assert(SetScrollSpeed(17) == 7)", "=scroll_speed"));
    assert(g_ui_theme.scroll_speed == 17.0f);

    g_ui_theme.window_color = Vector4(1.0f, 2.0f, 3.0f, 4.0f);
    assert(VM::RunString("local a, b, c, d = SetWindowColor(1, 2, 3, 4) assert(a == 1 and b == 2 and c == 3 and d == 4)", "=window_color"));
    assert(g_ui_theme.window_color.x == 1.0f && g_ui_theme.window_color.y == 2.0f && g_ui_theme.window_color.z == 3.0f && g_ui_theme.window_color.w == 4.0f);

    g_ui_theme.title_color = Vector4(2.0f, 3.0f, 4.0f, 5.0f);
    assert(VM::RunString("local a, b, c, d = SetTitleColor(1, 2, 3, 4) assert(a == 2 and b == 3 and c == 4 and d == 5)", "=title_color"));
    assert(g_ui_theme.title_color.x == 1.0f && g_ui_theme.title_color.y == 2.0f && g_ui_theme.title_color.z == 3.0f && g_ui_theme.title_color.w == 4.0f);

    g_ui_theme.border_color = Vector4(3.0f, 4.0f, 5.0f, 6.0f);
    assert(VM::RunString("local a, b, c, d = SetBorderColor(1, 2, 3, 4) assert(a == 3 and b == 4 and c == 5 and d == 6)", "=border_color"));
    assert(g_ui_theme.border_color.x == 1.0f && g_ui_theme.border_color.y == 2.0f && g_ui_theme.border_color.z == 3.0f && g_ui_theme.border_color.w == 4.0f);

    g_ui_theme.frame_color = Vector4(4.0f, 5.0f, 6.0f, 7.0f);
    assert(VM::RunString("local a, b, c, d = SetFrameColor(1, 2, 3, 4) assert(a == 4 and b == 5 and c == 6 and d == 7)", "=frame_color"));
    assert(g_ui_theme.frame_color.x == 1.0f && g_ui_theme.frame_color.y == 2.0f && g_ui_theme.frame_color.z == 3.0f && g_ui_theme.frame_color.w == 4.0f);

    g_ui_theme.frame_hot_color = Vector4(5.0f, 6.0f, 7.0f, 8.0f);
    assert(VM::RunString("local a, b, c, d = SetFrameHotColor(1, 2, 3, 4) assert(a == 5 and b == 6 and c == 7 and d == 8)", "=frame_hot_color"));
    assert(g_ui_theme.frame_hot_color.x == 1.0f && g_ui_theme.frame_hot_color.y == 2.0f && g_ui_theme.frame_hot_color.z == 3.0f && g_ui_theme.frame_hot_color.w == 4.0f);

    g_ui_theme.frame_active_color = Vector4(6.0f, 7.0f, 8.0f, 9.0f);
    assert(VM::RunString("local a, b, c, d = SetFrameActiveColor(1, 2, 3, 4) assert(a == 6 and b == 7 and c == 8 and d == 9)", "=frame_active_color"));
    assert(g_ui_theme.frame_active_color.x == 1.0f && g_ui_theme.frame_active_color.y == 2.0f && g_ui_theme.frame_active_color.z == 3.0f && g_ui_theme.frame_active_color.w == 4.0f);

    g_ui_theme.button_color = Vector4(7.0f, 8.0f, 9.0f, 10.0f);
    assert(VM::RunString("local a, b, c, d = SetButtonColor(1, 2, 3, 4) assert(a == 7 and b == 8 and c == 9 and d == 10)", "=button_color"));
    assert(g_ui_theme.button_color.x == 1.0f && g_ui_theme.button_color.y == 2.0f && g_ui_theme.button_color.z == 3.0f && g_ui_theme.button_color.w == 4.0f);

    g_ui_theme.button_hot_color = Vector4(8.0f, 9.0f, 10.0f, 11.0f);
    assert(VM::RunString("local a, b, c, d = SetButtonHotColor(1, 2, 3, 4) assert(a == 8 and b == 9 and c == 10 and d == 11)", "=button_hot_color"));
    assert(g_ui_theme.button_hot_color.x == 1.0f && g_ui_theme.button_hot_color.y == 2.0f && g_ui_theme.button_hot_color.z == 3.0f && g_ui_theme.button_hot_color.w == 4.0f);

    g_ui_theme.button_active_color = Vector4(9.0f, 10.0f, 11.0f, 12.0f);
    assert(VM::RunString("local a, b, c, d = SetButtonActiveColor(1, 2, 3, 4) assert(a == 9 and b == 10 and c == 11 and d == 12)", "=button_active_color"));
    assert(g_ui_theme.button_active_color.x == 1.0f && g_ui_theme.button_active_color.y == 2.0f && g_ui_theme.button_active_color.z == 3.0f && g_ui_theme.button_active_color.w == 4.0f);

    g_ui_theme.accent_color = Vector4(10.0f, 11.0f, 12.0f, 13.0f);
    assert(VM::RunString("local a, b, c, d = SetAccentColor(1, 2, 3, 4) assert(a == 10 and b == 11 and c == 12 and d == 13)", "=accent_color"));
    assert(g_ui_theme.accent_color.x == 1.0f && g_ui_theme.accent_color.y == 2.0f && g_ui_theme.accent_color.z == 3.0f && g_ui_theme.accent_color.w == 4.0f);

    g_ui_theme.window_padding = Vector4(11.0f, 12.0f, 13.0f, 14.0f);
    assert(VM::RunString("local a, b, c, d = SetWindowPadding(1, 2, 3, 4) assert(a == 11 and b == 12 and c == 13 and d == 14)", "=window_padding"));
    assert(g_ui_theme.window_padding.x == 1.0f && g_ui_theme.window_padding.y == 2.0f && g_ui_theme.window_padding.z == 3.0f && g_ui_theme.window_padding.w == 4.0f);

    g_ui_theme.frame_padding = Vector4(12.0f, 13.0f, 14.0f, 15.0f);
    assert(VM::RunString("local a, b, c, d = SetFramePadding(1, 2, 3, 4) assert(a == 12 and b == 13 and c == 14 and d == 15)", "=frame_padding"));
    assert(g_ui_theme.frame_padding.x == 1.0f && g_ui_theme.frame_padding.y == 2.0f && g_ui_theme.frame_padding.z == 3.0f && g_ui_theme.frame_padding.w == 4.0f);

    g_ui_theme.window_position = Vector2(5.0f, 6.0f);
    assert(VM::RunString("local x, y = SetWindowPosition(7, 8) assert(x == 5 and y == 6)", "=window_position"));
    assert(g_ui_theme.window_position.x == 7.0f && g_ui_theme.window_position.y == 8.0f);

    g_ui_theme = saved;
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    s_asset_dir = CommandLine::GetProgramPath().parent_path() / "Assets";

    // The asset manager mounts the manifest at start, and the test cooks an empty one.
    std::string manifest_error;
    assert(SaveRegistry(s_asset_dir, {}, manifest_error) != SaveResult::Failed);

    Log::SetSink(CaptureLog);

    // The UI comes up before the VM, which runs the Lua of the UI when it starts.
    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("AssetModule"));
    AssetManager::Get().MountCooked(false);
    Module::Register(Module::GetModule("UIModule"));
    Module::Register(Module::GetModule("VMModule"));

    CheckLayout();
    CheckNextSize();
    CheckWidgets();
    CheckWorldPanel();
    CheckOverlay();
    CheckTheme();

    Module::Unregister(Module::GetModule("VMModule"));
    Module::Unregister(Module::GetModule("UIModule"));
    Module::Unregister(Module::GetModule("AssetModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    assert(g_log.find("[Ensure]") == std::string::npos);

    std::filesystem::remove_all(s_asset_dir);

    return 0;
}
