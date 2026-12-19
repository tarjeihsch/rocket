#include "UI.h"

#include <algorithm>
#include <bit>
#include <Assertion.h>
#include <cfloat>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string_view>

#include <Asset.h>
#include <CVar.h>
#include <Graphics.h>
#include <GraphicsUtils.h>
#include <Hash.h>
#include <Input/Input.hpp>
#include <Log.h>
#include <Math/MathUtils.h>
#include <Module.h>
#include <TickScheduler.h>
#include <VM.h>

#include "UIGlobals.h"
#include "UIUtils.h"

// The quads of a batch or a world root, from its first, and layout pixels to clip space.
BEGIN_SHADER(UIShader)
    SHADER_VERTEX("Rocket/Shaders/UI/UI.vert.shader")
    SHADER_FRAGMENT("Rocket/Shaders/UI/UI.frag.shader")
    SHADER_BLEND(Alpha)
    BEGIN_SHADER_PARAMETERS()
        SHADER_ARRAY(UIQuadData, quads)
        SHADER_VALUE(Matrix4x4, transform)
    END_SHADER_PARAMETERS()
END_SHADER(UIShader)

// World-space UI depth tested against the level (reversed-Z), without depth writes so
// alpha edges and layered quads of one panel blend cleanly.
BEGIN_SHADER(UIWorldShader)
    SHADER_VERTEX("Rocket/Shaders/UI/UI.vert.shader")
    SHADER_FRAGMENT("Rocket/Shaders/UI/UI.frag.shader")
    SHADER_BLEND(Alpha)
    SHADER_DEPTH(true, false, GreaterOrEqual)
    BEGIN_SHADER_PARAMETERS()
        SHADER_ARRAY(UIQuadData, quads)
        SHADER_VALUE(Matrix4x4, transform)
    END_SHADER_PARAMETERS()
END_SHADER(UIWorldShader)

static Vector2i GetScreenExtent()
{
    if (!Module::IsRegistered("GraphicsModule"))
    {
        return Vector2i(0, 0);
    }

    Graphics::Device device;
    const Graphics::Image backbuffer = device.Backbuffer();
    return Vector2i(static_cast<i32>(backbuffer.width), static_cast<i32>(backbuffer.height));
}

// The buttons whose press belongs to the context it began over.
static constexpr Button MouseButtons[] = { Button::Left, Button::Middle, Button::Right };

// The ID of a labeled widget, or of a scope pushed on the ID stack.
static UIId GetID(std::string_view label)
{
    const StaticArray<UIId, UI_MAX_DEPTH>& id_stack = g_ui_context.id_stack;

    return HashName(label, id_stack[id_stack.Size() - 1]);
}

// The ID of an unlabeled element: its kind, seeded by its parent and its place
// among the siblings.
static UIId GetPositionalID(std::string_view kind)
{
    const StaticArray<UIParent, UI_MAX_DEPTH>& parent_stack = g_ui_context.parent_stack;
    const UIParent& parent = parent_stack[parent_stack.Size() - 1];

    return HashName(kind, parent.id + parent.child_count);
}

// Finds the element named id, or creates it, and declares it for this frame with
// the layout it has in it: the element becomes the last child of the open
// element, or a root when no element is open.
static UINode& DeclareElement(UIId id, const UILayout& layout, bool interactive)
{
    UIContext& context = g_ui_context;

    UINode& node = context.elements.try_emplace(id).first->second;

    // An element declared twice in a frame would be linked into the tree twice.
    // Two widgets with the same label in the same scope do this; see PushID.
    ensure(node.frame != context.frame);
    node.frame = context.frame;

    node.id = id;
    node.layout = layout;
    node.interactive = interactive;
    node.first_child = nullptr;
    node.next_sibling = nullptr;

    StaticArray<UIParent, UI_MAX_DEPTH>& parent_stack = context.parent_stack;

    if (parent_stack.Size() == 0)
    {
        node.parent = nullptr;
        context.roots.push_back(&node);
        return node;
    }

    UIParent& parent = parent_stack[parent_stack.Size() - 1];
    node.parent = parent.node;

    if (parent.last_child == nullptr)
    {
        parent.node->first_child = &node;
    }
    else
    {
        parent.last_child->next_sibling = &node;
    }

    parent.last_child = &node;
    ++parent.child_count;

    return node;
}

// Makes the element the parent of the elements declared until CloseElement.
static void OpenElement(UINode& node, UIId id)
{
    g_ui_context.parent_stack.Push(UIParent{ &node, id, nullptr, 0 });
}

static void CloseElement()
{
    g_ui_context.parent_stack.Pop();
}

static void SetRect(UINode& node, const Vector4& color, float border_width)
{
    node.has_rect = true;
    node.base_color = color;
    node.border_color = g_ui_theme.border_color;
    node.border_radius = g_ui_theme.border_radius;
    node.border_width = border_width;
}

static void SetText(UINode& node, std::string_view text)
{
    node.has_text = true;
    node.font = g_ui_theme.font;
    node.text = text;
    node.text_color = g_ui_theme.text_color;
    node.text_size = g_ui_theme.font_size;
}

// Gives the layout the size SetNextSize asked for, once.
static void TakeNextSize(UILayout& layout)
{
    UIContext& context = g_ui_context;

    if (context.has_next_size)
    {
        layout.width = context.next_width;
        layout.height = context.next_height;
        context.has_next_size = false;
    }
}

// The color of an interactive element: while pressed, while under the mouse, or
// otherwise.
static Vector4 GetStateColor(UIId id, const Vector4& color, const Vector4& hot_color, const Vector4& active_color)
{
    const UIContext& context = g_ui_context;

    if (context.active == id)
    {
        return active_color;
    }

    return context.hot == id ? hot_color : color;
}

// Makes the element active when the left button is pressed on it, until the
// button is released. Returns whether it is active, which includes the frame of
// the release.
static bool DragBehavior(UIId id)
{
    UIContext& context = g_ui_context;

    if (context.hot == id && Input::IsButtonPressed(Button::Left, Input::Context::UI))
    {
        context.active = id;
    }

    if (context.active != id)
    {
        return false;
    }

    if (Input::IsButtonReleased(Button::Left, Input::Context::UI))
    {
        context.active = InvalidUIId;
    }

    return true;
}

// Returns whether the element was clicked: pressed, then released while still
// under the mouse.
static bool ClickBehavior(UIId id)
{
    return DragBehavior(id) && Input::IsButtonReleased(Button::Left, Input::Context::UI) && g_ui_context.hot == id;
}

// A frame around text that clicks like a button. Returns whether it was clicked.
static bool ButtonElement(UIId id, std::string_view text, const Vector4& color)
{
    const bool clicked = ClickBehavior(id);

    UILayout layout;
    layout.direction = UIDirection::Row;
    layout.justify = UIJustify::Center;
    layout.align = UIAlign::Center;
    layout.padding = g_ui_theme.frame_padding;
    TakeNextSize(layout);

    UINode& button = DeclareElement(id, layout, true);
    SetRect(button, GetStateColor(id, color, g_ui_theme.button_hot_color, g_ui_theme.button_active_color), 0.0f);
    SetText(button, text);

    return clicked;
}

// The row a labeled widget lays out its frame and its label in. It stretches
// across its parent, so a frame that grows takes the room the label leaves.
static UINode& DeclareWidgetRow(UIId id, bool interactive)
{
    UILayout layout;
    layout.width = { UISizing::Grow, 1.0f };
    layout.direction = UIDirection::Row;
    layout.align = UIAlign::Center;
    layout.gap = g_ui_theme.spacing;

    return DeclareElement(id, layout, interactive);
}

static void DeclareLabel(UIId id, std::string_view label)
{
    SetText(DeclareElement(id, UILayout(), false), GetLabelText(label));
}

// The accent colored part of a bar, fraction of the bar wide from its left.
static void DeclareFill(UIId id, float fraction)
{
    UILayout layout;
    layout.position = UIPosition::Absolute;
    layout.width = { UISizing::Percent, Math::Clamp(fraction, 0.0f, 1.0f) };
    layout.height = { UISizing::Percent, 1.0f };

    SetRect(DeclareElement(id, layout, false), g_ui_theme.accent_color, 0.0f);
}

// The accent colored part of a timeline track from start to end of its length.
static void DeclareSpan(float start, float end, float length, float width)
{
    UILayout layout;
    layout.position = UIPosition::Absolute;
    layout.anchor = Vector2(start / length, 0.0f);
    layout.width = { UISizing::Fixed, Math::Max((end - start) / length * width, 1.0f) };
    layout.height = { UISizing::Percent, 1.0f };

    UINode& span = DeclareElement(GetPositionalID("#span"), layout, false);
    SetRect(span, g_ui_theme.accent_color, 0.0f);
    span.border_radius = 0.0f;
}

bool UI::BeginWindow(const char* title, bool* open)
{
    UIContext& context = g_ui_context;

    const UIId id = GetID(title);
    const UIId title_id = HashName("#title", id);
    const Vector2 mouse = Input::GetAxis2D();

    UILayout layout;
    layout.position = UIPosition::Absolute;
    layout.offset = g_ui_theme.window_position;
    TakeNextSize(layout);

    // A window stays where it was left.
    const auto element = context.elements.find(id);

    if (element != context.elements.end())
    {
        layout.offset = element->second.layout.offset;
    }

    // Dragging the title bar moves the window.
    if (context.hot == title_id && Input::IsButtonPressed(Button::Left, Input::Context::UI))
    {
        context.drag_offset = mouse - layout.offset;
    }

    if (DragBehavior(title_id))
    {
        layout.offset = mouse - context.drag_offset;
    }

    UINode& window = DeclareElement(id, layout, true);

    // A window opens over the others, and a press anywhere in it brings it back
    // to the front.
    if (window.layer == 0 || (context.hot_root == &window && Input::IsButtonPressed(Button::Left, Input::Context::UI)))
    {
        window.layer = context.next_layer++;
    }

    SetRect(window, g_ui_theme.window_color, g_ui_theme.border_width);

    const bool visible = open == nullptr || *open;

    // A closed window keeps its place and its elements, but is neither laid out
    // nor drawn.
    if (!visible)
    {
        context.roots.pop_back();
    }

    context.id_stack.Push(id);
    OpenElement(window, id);

    UILayout title_layout;
    title_layout.width = { UISizing::Grow, 1.0f };
    title_layout.direction = UIDirection::Row;
    title_layout.justify = UIJustify::SpaceBetween;
    title_layout.align = UIAlign::Center;
    title_layout.padding = g_ui_theme.frame_padding;
    title_layout.gap = g_ui_theme.spacing;

    UINode& title_bar = DeclareElement(title_id, title_layout, true);
    SetRect(title_bar, g_ui_theme.title_color, 0.0f);
    OpenElement(title_bar, title_id);

    SetText(DeclareElement(HashName("#text", title_id), UILayout(), false), GetLabelText(title));

    if (open != nullptr && ButtonElement(HashName("#close", id), "x", Vector4()))
    {
        *open = false;
    }

    CloseElement();

    UILayout body_layout;
    body_layout.width = { UISizing::Grow, 1.0f };
    body_layout.padding = g_ui_theme.window_padding;
    body_layout.gap = g_ui_theme.spacing;

    const UIId body_id = HashName("#body", id);
    OpenElement(DeclareElement(body_id, body_layout, false), body_id);

    return visible;
}

void UI::EndWindow()
{
    CloseElement();
    CloseElement();
    g_ui_context.id_stack.Pop();
}

void UI::BeginRow()
{
    UILayout layout;
    layout.direction = UIDirection::Row;
    layout.align = UIAlign::Center;
    layout.gap = g_ui_theme.spacing;
    TakeNextSize(layout);

    const UIId id = GetPositionalID("#row");
    OpenElement(DeclareElement(id, layout, false), id);
}

void UI::EndRow()
{
    CloseElement();
}

void UI::BeginColumn()
{
    UILayout layout;
    layout.gap = g_ui_theme.spacing;
    TakeNextSize(layout);

    const UIId id = GetPositionalID("#column");
    OpenElement(DeclareElement(id, layout, false), id);
}

void UI::EndColumn()
{
    CloseElement();
}

void UI::BeginPanel(const char* id, const UILayout& layout)
{
    const UIId panel_id = GetID(id);

    UILayout panel_layout = layout;
    TakeNextSize(panel_layout);

    UINode& panel = DeclareElement(panel_id, panel_layout, false);
    SetRect(panel, g_ui_theme.window_color, 0.0f);

    g_ui_context.id_stack.Push(panel_id);
    OpenElement(panel, panel_id);
}

void UI::EndPanel()
{
    CloseElement();
    g_ui_context.id_stack.Pop();
}

void UI::BeginOverlay(const char* id, const UILayout& layout)
{
    UIContext& context = g_ui_context;

    ensure(context.parent_stack.Size() == 0);

    const UIId overlay_id = GetID(id);

    UILayout overlay_layout = layout;
    TakeNextSize(overlay_layout);

    UINode& overlay = DeclareElement(overlay_id, overlay_layout, true);
    overlay.layer = UIOverlayLayer;
    SetRect(overlay, g_ui_theme.window_color, 0.0f);

    context.id_stack.Push(overlay_id);
    OpenElement(overlay, overlay_id);
}

void UI::ClearActive()
{
    g_ui_context.active = InvalidUIId;
}

void UI::BeginWorldPanel(const char* id, const Matrix4x4f& transform, const UILayout& layout)
{
    UIContext& context = g_ui_context;

    ensure(context.parent_stack.Size() == 0);

    BeginPanel(id, layout);

    // The panel is a root of the level, which the layout of the screen leaves
    // out. The layout runs down from its top left and y points up in the level,
    // so the transform flips it.
    context.roots.pop_back();
    context.world_roots.push_back({ context.parent_stack[context.parent_stack.Size() - 1].node, transform * Matrix4x4f::Scale(Vector3(1.0f, -1.0f, 1.0f)), 0, 0 });
}

float UI::BeginScrollView(const char* id, float height)
{
    const UIId view_id = GetID(id);

    UILayout layout;
    layout.width = { UISizing::Grow, 1.0f };
    layout.height = { UISizing::Fixed, height };
    layout.gap = g_ui_theme.spacing;
    layout.overflow = UIOverflow::Scroll;
    TakeNextSize(layout);

    // Interactive, so the wheel finds it wherever its children leave room.
    UINode& view = DeclareElement(view_id, layout, true);

    g_ui_context.id_stack.Push(view_id);
    OpenElement(view, view_id);

    return view.scroll;
}

void UI::EndScrollView()
{
    CloseElement();
    g_ui_context.id_stack.Pop();
}

void UI::SetNextSize(UISize width, UISize height)
{
    UIContext& context = g_ui_context;
    context.next_width = width;
    context.next_height = height;
    context.has_next_size = true;
}

bool UI::Button(const char* label)
{
    return ButtonElement(GetID(label), GetLabelText(label), g_ui_theme.button_color);
}

bool UI::Checkbox(const char* label, bool* value)
{
    const UIId id = GetID(label);

    // The label clicks the box too, as the row is what is interactive.
    const bool clicked = ClickBehavior(id);

    if (clicked)
    {
        *value = !*value;
    }

    OpenElement(DeclareWidgetRow(id, true), id);

    // The box is as tall as a frame, and holds the mark while checked.
    const float box_size = g_ui_theme.font_size + g_ui_theme.frame_padding.y + g_ui_theme.frame_padding.w;
    const float mark_inset = g_ui_theme.frame_padding.y;

    UILayout box_layout;
    box_layout.width = { UISizing::Fixed, box_size };
    box_layout.height = { UISizing::Fixed, box_size };
    box_layout.padding = Vector4(mark_inset, mark_inset, mark_inset, mark_inset);
    TakeNextSize(box_layout);

    const UIId box_id = HashName("#box", id);
    UINode& box = DeclareElement(box_id, box_layout, false);
    SetRect(box, GetStateColor(id, g_ui_theme.frame_color, g_ui_theme.frame_hot_color, g_ui_theme.frame_active_color), 0.0f);

    if (*value)
    {
        UILayout mark_layout;
        mark_layout.width = { UISizing::Grow, 1.0f };
        mark_layout.height = { UISizing::Grow, 1.0f };

        OpenElement(box, box_id);
        SetRect(DeclareElement(HashName("#mark", id), mark_layout, false), g_ui_theme.accent_color, 0.0f);
        CloseElement();
    }

    DeclareLabel(HashName("#label", id), label);
    CloseElement();

    return clicked;
}

bool UI::SliderFloat(const char* label, float* value, float min, float max)
{
    UIContext& context = g_ui_context;

    const UIId id = GetID(label);
    const UIId track_id = HashName("#track", id);

    bool changed = false;

    // While held, the value follows the mouse across the track as it was drawn.
    if (DragBehavior(track_id))
    {
        const UINode& track = context.elements.at(track_id);
        const float fraction = Math::Clamp((Input::GetAxis2D().x - track.rect.position.x) / track.rect.size.x, 0.0f, 1.0f);
        const float new_value = Math::Lerp(min, max, fraction);

        changed = new_value != *value;
        *value = new_value;
    }

    OpenElement(DeclareWidgetRow(id, false), id);

    UILayout track_layout;
    track_layout.width = { UISizing::Fixed, g_ui_theme.item_width };
    track_layout.direction = UIDirection::Row;
    track_layout.justify = UIJustify::Center;
    track_layout.align = UIAlign::Center;
    track_layout.padding = g_ui_theme.frame_padding;
    TakeNextSize(track_layout);

    UINode& track = DeclareElement(track_id, track_layout, true);
    SetRect(track, GetStateColor(track_id, g_ui_theme.frame_color, g_ui_theme.frame_hot_color, g_ui_theme.frame_active_color), 0.0f);
    OpenElement(track, track_id);

    DeclareFill(HashName("#fill", id), (*value - min) / (max - min));

    char text[32];
    snprintf(text, sizeof(text), "%.3f", *value);
    SetText(DeclareElement(HashName("#value", id), UILayout(), false), text);

    CloseElement();

    DeclareLabel(HashName("#label", id), label);
    CloseElement();

    return changed;
}

bool UI::InputText(const char* label, std::string* text)
{
    UIContext& context = g_ui_context;

    const UIId id = GetID(label);
    const UIId field_id = HashName("#field", id);

    bool changed = false;

    // A press on the field starts editing, which lasts past the release.
    if (context.hot == field_id && Input::IsButtonPressed(Button::Left, Input::Context::UI))
    {
        context.active = field_id;
    }

    if (context.active == field_id)
    {
        // The fonts hold the printable ASCII characters only.
        for (const char* character = Input::GetTextInput(Input::Context::UI); *character != '\0'; ++character)
        {
            if (*character >= ' ' && *character <= '~')
            {
                text->push_back(*character);
                changed = true;
            }
        }

        if (Input::IsKeyPressed(Key::Backspace, Input::Context::UI) && !text->empty())
        {
            text->pop_back();
            changed = true;
        }

        if (Input::IsKeyPressed(Key::Enter, Input::Context::UI) || Input::IsKeyPressed(Key::Escape, Input::Context::UI))
        {
            context.active = InvalidUIId;
        }
    }

    OpenElement(DeclareWidgetRow(id, false), id);

    UILayout field_layout;
    field_layout.width = { UISizing::Fixed, g_ui_theme.item_width };
    field_layout.direction = UIDirection::Row;
    field_layout.align = UIAlign::Center;
    field_layout.padding = g_ui_theme.frame_padding;
    field_layout.overflow = UIOverflow::Clip;
    TakeNextSize(field_layout);

    UINode& field = DeclareElement(field_id, field_layout, true);
    SetRect(field, GetStateColor(field_id, g_ui_theme.frame_color, g_ui_theme.frame_hot_color, g_ui_theme.frame_active_color), 0.0f);
    OpenElement(field, field_id);

    SetText(DeclareElement(HashName("#text", id), UILayout(), false), *text);

    // The caret stands after the last character while the text is edited.
    if (context.active == field_id)
    {
        const LinearColor& color = g_ui_theme.text_color;

        UILayout caret_layout;
        caret_layout.width = { UISizing::Fixed, 2.0f };
        caret_layout.height = { UISizing::Fixed, g_ui_theme.font_size };

        SetRect(DeclareElement(HashName("#caret", id), caret_layout, false), Vector4(color.R, color.G, color.B, color.A), 0.0f);
    }

    CloseElement();

    DeclareLabel(HashName("#label", id), label);
    CloseElement();

    return changed;
}

bool UI::TreeNode(const char* label)
{
    UIContext& context = g_ui_context;
    const UIId id = GetID(label);

    // The open nodes are kept by ID, so a node stays open while a closed parent
    // leaves it undeclared.
    if (ClickBehavior(id) && context.open_tree_nodes.erase(id) == 0)
    {
        context.open_tree_nodes.insert(id);
    }

    const bool open = context.open_tree_nodes.contains(id);

    UILayout header_layout;
    header_layout.width = { UISizing::Grow, 1.0f };
    header_layout.direction = UIDirection::Row;
    header_layout.align = UIAlign::Center;
    header_layout.padding = g_ui_theme.frame_padding;
    TakeNextSize(header_layout);

    UINode& header = DeclareElement(id, header_layout, true);
    SetRect(header, GetStateColor(id, Vector4(), g_ui_theme.button_color, g_ui_theme.button_hot_color), 0.0f);

    std::string text = open ? "- " : "+ ";
    text += GetLabelText(label);
    SetText(header, text);

    if (!open)
    {
        return false;
    }

    context.id_stack.Push(id);

    UILayout children_layout;
    children_layout.width = { UISizing::Grow, 1.0f };
    children_layout.padding = Vector4(g_ui_theme.indent, 0.0f, 0.0f, 0.0f);
    children_layout.gap = g_ui_theme.spacing;

    const UIId children_id = HashName("#children", id);
    OpenElement(DeclareElement(children_id, children_layout, false), children_id);

    return true;
}

void UI::EndTreeNode()
{
    CloseElement();
    g_ui_context.id_stack.Pop();
}

void UI::Text(const char* format, ...)
{
    char text[UI_TEXT_FORMAT_CAPACITY];

    va_list arguments;
    va_start(arguments, format);
    vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);

    UILayout layout;
    TakeNextSize(layout);

    SetText(DeclareElement(GetPositionalID("#text"), layout, false), text);
}

void UI::Image(u64 image, Vector2 size)
{
    UILayout layout;
    layout.width = { UISizing::Fixed, size.x };
    layout.height = { UISizing::Fixed, size.y };
    TakeNextSize(layout);

    UINode& node = DeclareElement(GetPositionalID("#image"), layout, false);
    node.has_image = true;
    node.image_id = image;
    node.image_uv = Vector4(0.0f, 0.0f, 1.0f, 1.0f);
    node.image_tint = Vector4(1.0f, 1.0f, 1.0f, 1.0f);
}

bool UI::Sprite(u64 sheet, std::string_view name, Vector2 size)
{
    const std::optional<Graphics::Sprite> sprite = Graphics::FindSprite(sheet, name);

    if (!sprite)
    {
        return false;
    }

    if (size.x <= 0.0f && size.y <= 0.0f)
    {
        size = sprite->size;
    }
    else if (size.x <= 0.0f)
    {
        size.x = size.y * sprite->size.x / sprite->size.y;
    }
    else if (size.y <= 0.0f)
    {
        size.y = size.x * sprite->size.y / sprite->size.x;
    }

    UILayout layout;
    layout.width = { UISizing::Fixed, size.x };
    layout.height = { UISizing::Fixed, size.y };
    TakeNextSize(layout);

    UINode& node = DeclareElement(GetPositionalID("#sprite"), layout, false);
    node.has_image = true;
    node.image_id = sprite->atlas;
    node.image_uv = sprite->uv_rect;
    node.image_tint = Vector4(1.0f, 1.0f, 1.0f, 1.0f);
    return true;
}

void UI::ProgressBar(float fraction, const char* overlay)
{
    const UIId id = GetPositionalID("#progress");

    UILayout layout;
    layout.width = { UISizing::Fixed, g_ui_theme.item_width };
    layout.direction = UIDirection::Row;
    layout.justify = UIJustify::Center;
    layout.align = UIAlign::Center;
    layout.padding = g_ui_theme.frame_padding;
    TakeNextSize(layout);

    UINode& bar = DeclareElement(id, layout, false);
    SetRect(bar, g_ui_theme.frame_color, 0.0f);
    OpenElement(bar, id);

    DeclareFill(HashName("#fill", id), fraction);

    char percentage[8];
    snprintf(percentage, sizeof(percentage), "%.0f%%", Math::Clamp(fraction, 0.0f, 1.0f) * 100.0f);
    SetText(DeclareElement(HashName("#text", id), UILayout(), false), overlay != nullptr ? overlay : percentage);

    CloseElement();
}

void UI::Timeline(const char* label, std::span<const Vector2> spans, float length)
{
    UIContext& context = g_ui_context;

    const UIId id = GetID(label);
    const UIId track_id = HashName("#track", id);

    OpenElement(DeclareWidgetRow(id, false), id);

    // As high as a slider's track, which its text sets.
    UILayout track_layout;
    track_layout.width = { UISizing::Fixed, g_ui_theme.item_width };
    track_layout.height = { UISizing::Fixed, g_ui_theme.font_size + g_ui_theme.frame_padding.y + g_ui_theme.frame_padding.w };
    track_layout.overflow = UIOverflow::Clip;
    TakeNextSize(track_layout);

    // The pixels the spans are measured in. A track that is not a fixed width has
    // its width from its last layout, and the item width before its first.
    float width = g_ui_theme.item_width;

    if (track_layout.width.sizing == UISizing::Fixed)
    {
        width = track_layout.width.value;
    }
    else if (const auto found = context.elements.find(track_id); found != context.elements.end() && found->second.rect.size.x > 0.0f)
    {
        width = found->second.rect.size.x;
    }

    UINode& track = DeclareElement(track_id, track_layout, false);
    SetRect(track, g_ui_theme.frame_color, 0.0f);
    OpenElement(track, track_id);

    if (length > 0.0f && width > 0.0f)
    {
        // So a track draws at most about a rect per pixel, however many spans it has.
        const float pixel = length / width;

        bool merging = false;
        float first = 0.0f;
        float last = 0.0f;

        for (const Vector2& span : spans)
        {
            const float start = Math::Clamp(static_cast<float>(span.x), 0.0f, length);
            const float end = Math::Clamp(static_cast<float>(span.y), start, length);

            // A span that overlaps the one before, as one that ran inside it does,
            // or starts within a pixel of its end, joins it.
            if (merging && start <= last + pixel && end + pixel >= first)
            {
                first = Math::Min(first, start);
                last = Math::Max(last, end);

                continue;
            }

            if (merging)
            {
                DeclareSpan(first, last, length, width);
            }

            first = start;
            last = end;
            merging = true;
        }

        if (merging)
        {
            DeclareSpan(first, last, length, width);
        }
    }

    CloseElement();

    DeclareLabel(HashName("#label", id), label);
    CloseElement();
}

void UI::PushID(const char* id)
{
    g_ui_context.id_stack.Push(GetID(id));
}

void UI::PushID(int id)
{
    g_ui_context.id_stack.Push(GetID(std::string_view(reinterpret_cast<const char*>(&id), sizeof(id))));
}

void UI::PopID()
{
    g_ui_context.id_stack.Pop();
}

static const UISize& GetAxisSize(const UILayout& layout, u32 axis)
{
    return axis == 0 ? layout.width : layout.height;
}

// The size of an axis before the parent is laid out: Fixed is final, Fit and
// Grow wrap the content, and Percent waits for the size of the parent.
static float MeasureAxis(const UISize& size, float content)
{
    switch (size.sizing)
    {
        case UISizing::Fixed: return size.value;
        case UISizing::Percent: return 0.0f;
        default: return content;
    }
}

static float GetAlignOffset(UIAlign align, float space)
{
    switch (align)
    {
        case UIAlign::Center: return space * 0.5f;
        case UIAlign::End: return space;
        default: return 0.0f;
    }
}

// SpaceBetween starts at the start, and spreads the space between the children
// instead.
static float GetJustifyOffset(UIJustify justify, float space)
{
    switch (justify)
    {
        case UIJustify::Center: return space * 0.5f;
        case UIJustify::End: return space;
        default: return 0.0f;
    }
}

// Sizes the element from its content, children first: the size of its own text,
// or of its children in the flow laid along the main axis.
static void Measure(UINode& node)
{
    const UILayout& layout = node.layout;
    const u32 main = layout.direction == UIDirection::Row ? 0 : 1;
    const u32 cross = 1 - main;

    Vector2 content;

    if (node.has_text)
    {
        const Font* font = FindFont(node.font);

        // Text whose font is not loaded is not drawn either.
        if (font != nullptr)
        {
            content = MeasureText(*font, node.text, node.text_size);
        }

        node.content.size = content;
    }

    UINode* child = node.first_child;
    u32 count = 0;

    while (child != nullptr)
    {
        Measure(*child);

        // An absolute child is out of the flow, so it takes no room.
        if (child->layout.position == UIPosition::Relative)
        {
            content.data[main] += child->rect.size.data[main];
            content.data[cross] = Math::Max(content.data[cross], child->rect.size.data[cross]);
            ++count;
        }

        child = child->next_sibling;
    }

    if (count > 1)
    {
        content.data[main] += layout.gap * static_cast<float>(count - 1);
    }

    node.rect.size = Vector2(
        MeasureAxis(layout.width, content.x + layout.padding.x + layout.padding.z),
        MeasureAxis(layout.height, content.y + layout.padding.y + layout.padding.w));
}

// Sizes and places an element out of the flow against a box: the box of its
// parent, or the screen for a root.
static void PlaceAbsolute(UINode& node, const UIRect& box)
{
    const UILayout& layout = node.layout;

    for (u32 axis = 0; axis < 2; ++axis)
    {
        const UISize& size = GetAxisSize(layout, axis);

        if (size.sizing == UISizing::Percent)
        {
            node.rect.size.data[axis] = size.value * box.size.data[axis];
        }
        else if (size.sizing == UISizing::Grow)
        {
            node.rect.size.data[axis] = box.size.data[axis];
        }

        node.rect.position.data[axis] = box.position.data[axis]
            + layout.anchor.data[axis] * box.size.data[axis]
            - layout.pivot.data[axis] * node.rect.size.data[axis]
            + layout.offset.data[axis];
    }
}

// Sizes and places the children of an element whose box is final, and adds the
// element to the draw order. clip is the part of the screen the element may
// draw to.
static void Arrange(UINode& node, const UIRect& clip)
{
    const UILayout& layout = node.layout;
    const u32 main = layout.direction == UIDirection::Row ? 0 : 1;
    const u32 cross = 1 - main;

    node.clip = clip;
    g_ui_context.draw_order.push_back(&node);

    UIRect content;
    content.position = Vector2(node.rect.position.x + layout.padding.x, node.rect.position.y + layout.padding.y);
    content.size = Vector2(node.rect.size.x - layout.padding.x - layout.padding.z, node.rect.size.y - layout.padding.y - layout.padding.w);

    // The element's own text sits in the content box like a single child.
    node.content.position.data[main] = content.position.data[main] + GetJustifyOffset(layout.justify, content.size.data[main] - node.content.size.data[main]);
    node.content.position.data[cross] = content.position.data[cross] + GetAlignOffset(layout.align, content.size.data[cross] - node.content.size.data[cross]);

    // Percent sizes, and Grow across the main axis, are fractions of the content
    // box.
    UINode* child = node.first_child;
    float used = 0.0f;
    float grow = 0.0f;
    u32 count = 0;

    while (child != nullptr)
    {
        if (child->layout.position == UIPosition::Relative)
        {
            for (u32 axis = 0; axis < 2; ++axis)
            {
                const UISize& size = GetAxisSize(child->layout, axis);

                if (size.sizing == UISizing::Percent)
                {
                    child->rect.size.data[axis] = size.value * content.size.data[axis];
                }
            }

            if (GetAxisSize(child->layout, cross).sizing == UISizing::Grow)
            {
                child->rect.size.data[cross] = Math::Max(child->rect.size.data[cross], content.size.data[cross]);
            }

            if (GetAxisSize(child->layout, main).sizing == UISizing::Grow)
            {
                grow += GetAxisSize(child->layout, main).value;
            }

            used += child->rect.size.data[main];
            ++count;
        }

        child = child->next_sibling;
    }

    if (count > 1)
    {
        used += layout.gap * static_cast<float>(count - 1);
    }

    // The room the children leave goes to the ones that grow, by weight, or else
    // spaces them out as justify says.
    const float space = Math::Max(content.size.data[main] - used, 0.0f);
    float cursor = content.position.data[main];
    float gap = layout.gap;

    if (grow == 0.0f)
    {
        cursor += GetJustifyOffset(layout.justify, space);

        if (layout.justify == UIJustify::SpaceBetween && count > 1)
        {
            gap += space / static_cast<float>(count - 1);
        }
    }

    // A scrolling element moves its children back along the main axis, until the
    // last one reaches the end of the content box.
    if (layout.overflow == UIOverflow::Scroll)
    {
        node.scroll_max = Math::Max(used - content.size.data[main], 0.0f);
        node.scroll = Math::Clamp(node.scroll, 0.0f, node.scroll_max);
        cursor -= node.scroll;
    }

    const UIRect child_clip = layout.overflow == UIOverflow::Visible ? clip : IntersectRects(clip, content);

    child = node.first_child;

    while (child != nullptr)
    {
        if (child->layout.position == UIPosition::Absolute)
        {
            PlaceAbsolute(*child, node.rect);
        }
        else
        {
            const UISize& main_size = GetAxisSize(child->layout, main);

            // A weight of zero takes no share.
            if (main_size.sizing == UISizing::Grow && grow > 0.0f)
            {
                child->rect.size.data[main] += space * main_size.value / grow;
            }

            child->rect.position.data[main] = cursor + child->layout.offset.data[main];
            child->rect.position.data[cross] = content.position.data[cross]
                + GetAlignOffset(layout.align, content.size.data[cross] - child->rect.size.data[cross])
                + child->layout.offset.data[cross];

            cursor += child->rect.size.data[main] + gap;
        }

        Arrange(*child, child_clip);

        child = child->next_sibling;
    }
}

// Decides what the mouse is over before anything reads the frame's input, and
// takes the input the UI uses from the game.
static void TickUINewFrame(float delta_time)
{
    UIContext& context = g_ui_context;

    ++context.frame;
    context.roots.clear();
    context.world_roots.clear();
    context.has_world_view = false;
    context.world_depth = {};
    context.id_stack.Clear();

    // The seed of the IDs declared outside any scope.
    context.id_stack.Push(HashName("UI"));

    const Vector2 mouse = Input::GetAxis2D();

    // The topmost interactive element under the mouse, as drawn last frame.
    UINode* hit = nullptr;

    for (auto iterator = context.draw_order.rbegin(); iterator != context.draw_order.rend(); ++iterator)
    {
        const UINode& node = **iterator;

        if (node.interactive && ContainsPoint(node.rect, mouse) && ContainsPoint(node.clip, mouse))
        {
            hit = *iterator;
            break;
        }
    }

    bool pressed = false;
    bool held = false;

    for (const Button button : MouseButtons)
    {
        pressed |= Input::IsButtonPressed(button, Input::Context::UI);
        held |= Input::IsButtonDown(button, Input::Context::UI);
    }

    // A press belongs to the context it began over until it is released, so a
    // drag that starts in the level keeps turning the camera across a window.
    if (pressed)
    {
        context.mouse_owner = hit != nullptr ? Input::Context::UI : Input::Context::Game;
    }

    if (held && context.mouse_owner == Input::Context::Game)
    {
        hit = nullptr;
    }

    const UIId hit_id = hit != nullptr ? hit->id : InvalidUIId;

    // A press anywhere but on the active element ends it, such as the edit of a
    // text field.
    if (pressed && hit_id != context.active)
    {
        context.active = InvalidUIId;
    }

    context.hot = context.active == InvalidUIId || context.active == hit_id ? hit_id : InvalidUIId;

    // The wheel scrolls the innermost scrolling element under the mouse.
    float wheel = Input::GetMouseWheelDelta(Input::Context::UI);
    context.hot_root = nullptr;

    for (UINode* node = hit; node != nullptr; node = node->parent)
    {
        if (node->layout.overflow == UIOverflow::Scroll)
        {
            node->scroll = Math::Clamp(node->scroll - wheel * g_ui_theme.scroll_speed, 0.0f, node->scroll_max);
            wheel = 0.0f;
        }

        context.hot_root = node;
    }

    if (hit != nullptr || context.active != InvalidUIId)
    {
        Input::Capture(Input::Context::UI, Input::Device::Mouse);
    }

    if (context.active != InvalidUIId)
    {
        Input::Capture(Input::Context::UI, Input::Device::Keyboard);
    }
}

// The pixels a clip rect touches.
static Vector4i MakeScissor(const UIRect& clip)
{
    const i32 left = static_cast<i32>(std::floor(clip.position.x));
    const i32 top = static_cast<i32>(std::floor(clip.position.y));
    const i32 right = static_cast<i32>(std::ceil(clip.position.x + clip.size.x));
    const i32 bottom = static_cast<i32>(std::ceil(clip.position.y + clip.size.y));

    return Vector4i(left, top, right - left, bottom - top);
}

// Appends what the element draws, back to front: its rect, its image, its text.
static void AddNodeQuads(std::vector<UIQuadData>& quads, const UINode& node)
{
    const Vector4 rect(node.rect.position.x, node.rect.position.y, node.rect.size.x, node.rect.size.y);

    if (node.has_rect)
    {
        AddRectQuad(quads, rect, node);
    }

    if (node.has_image)
    {
        AddImageQuad(quads, rect, node);
    }

    if (node.has_text)
    {
        AddTextQuads(quads, node.content.position, node);
    }
}

// Destroys the elements the frame did not declare, lays out the rest, and builds
// the draw list from the layout. The layout is also what the hit test of the next
// frame reads.
static void TickUIEndFrame(float delta_time)
{
    UIContext& context = g_ui_context;

    // Every Begin was closed by its End.
    ensure(context.parent_stack.Size() == 0 && context.id_stack.Size() == 1);

    for (auto iterator = context.elements.begin(); iterator != context.elements.end();)
    {
        if (iterator->second.frame == context.frame)
        {
            ++iterator;
            continue;
        }

        if (context.active == iterator->first)
        {
            context.active = InvalidUIId;
        }

        iterator = context.elements.erase(iterator);
    }

    std::stable_sort(context.roots.begin(), context.roots.end(), [](const UINode* a, const UINode* b)
    {
        return a->layer < b->layer;
    });

    const Vector2i extent = GetScreenExtent();
    const UIRect screen = { Vector2(0.0f, 0.0f), Vector2(static_cast<float>(extent.x), static_cast<float>(extent.y)) };

    context.draw_order.clear();

    for (UINode* root : context.roots)
    {
        Measure(*root);
        PlaceAbsolute(*root, screen);
        Arrange(*root, screen);
    }

    // The elements are drawn back to front in the order the layout put them in,
    // and a batch is a run of them that share a clip rect.
    context.quads.clear();
    context.batches.clear();

    UIRect clip;

    for (const UINode* node : context.draw_order)
    {
        // An element clipped out of sight draws nothing.
        if (node->clip.size.x <= 0.0f || node->clip.size.y <= 0.0f)
        {
            continue;
        }

        if (node->clip != clip)
        {
            clip = node->clip;
            context.batches.push_back({ MakeScissor(clip), static_cast<u32>(context.quads.size()), 0 });
        }

        AddNodeQuads(context.quads, *node);

        UIDrawBatch& batch = context.batches.back();
        batch.quad_count = static_cast<u32>(context.quads.size()) - batch.first_quad;
    }

    // A world root has no screen to fit or clip to: it is laid out in pixels around
    // its origin. Its elements leave the draw order once their quads are built, as
    // the mouse is not over them.
    const float limit = FLT_MAX * 0.5f;
    const UIRect unbounded = { Vector2(-limit, -limit), Vector2(limit * 2.0f, limit * 2.0f) };

    for (UIWorldRoot& root : context.world_roots)
    {
        Measure(*root.node);
        PlaceAbsolute(*root.node, UIRect());

        const size_t first = context.draw_order.size();
        Arrange(*root.node, unbounded);

        root.first_quad = static_cast<u32>(context.quads.size());

        for (size_t index = first; index < context.draw_order.size(); ++index)
        {
            const UINode* node = context.draw_order[index];

            // An element wholly outside its clip rect draws nothing.
            const UIRect visible = IntersectRects(node->rect, node->clip);
            if (visible.size.x > 0.0f && visible.size.y > 0.0f)
            {
                AddNodeQuads(context.quads, *node);
            }
        }

        root.quad_count = static_cast<u32>(context.quads.size()) - root.first_quad;
        context.draw_order.resize(first);
    }
}

// The layout and the enums as the declarations in the Lua source below lay them out.
static_assert(sizeof(UISize) == 8 && offsetof(UISize, value) == 4);
static_assert(sizeof(UILayout) == 72 && offsetof(UILayout, width) == 4 && offsetof(UILayout, height) == 12 && offsetof(UILayout, anchor) == 20
    && offsetof(UILayout, pivot) == 28 && offsetof(UILayout, offset) == 36 && offsetof(UILayout, direction) == 44
    && offsetof(UILayout, padding) == 48 && offsetof(UILayout, gap) == 64 && offsetof(UILayout, overflow) == 68);
static_assert(sizeof(Matrix4x4f) == 16 * sizeof(float));

static_assert(u8(UIPosition::Relative) == 0 && u8(UIPosition::Absolute) == 1);
static_assert(u8(UISizing::Fit) == 0 && u8(UISizing::Grow) == 1 && u8(UISizing::Fixed) == 2 && u8(UISizing::Percent) == 3);
static_assert(u8(UIDirection::Row) == 0 && u8(UIDirection::Column) == 1);
static_assert(u8(UIJustify::Start) == 0 && u8(UIJustify::Center) == 1 && u8(UIJustify::End) == 2 && u8(UIJustify::SpaceBetween) == 3);
static_assert(u8(UIAlign::Start) == 0 && u8(UIAlign::Center) == 1 && u8(UIAlign::End) == 2);
static_assert(u8(UIOverflow::Visible) == 0 && u8(UIOverflow::Clip) == 1 && u8(UIOverflow::Scroll) == 2);

// Sets a variable of the theme and gives back the one it replaced.
template<typename T>
static T SwapTheme(T& variable, T value)
{
    const T previous = variable;
    variable = value;

    return previous;
}

static void SwapThemeVector4(Vector4& variable, const float* value, float* previous)
{
    if (previous != nullptr)
    {
        previous[0] = variable.x;
        previous[1] = variable.y;
        previous[2] = variable.z;
        previous[3] = variable.w;
    }

    variable = Vector4(value[0], value[1], value[2], value[3]);
}

// The C bridge of the ui module, declared in UI.h. Every Begin is closed by its End, inside a frame.
extern "C"
{
UI_API bool UI_BeginWindow(const char* title, bool* open)
{
    return UI::BeginWindow(title, open);
}

UI_API void UI_EndWindow()
{
    UI::EndWindow();
}

UI_API void UI_BeginRow()
{
    UI::BeginRow();
}

UI_API void UI_EndRow()
{
    UI::EndRow();
}

UI_API void UI_BeginColumn()
{
    UI::BeginColumn();
}

UI_API void UI_EndColumn()
{
    UI::EndColumn();
}

UI_API void UI_BeginPanel(const char* id, const UILayout* layout)
{
    UI::BeginPanel(id, *layout);
}

UI_API void UI_EndPanel()
{
    UI::EndPanel();
}

UI_API void UI_BeginOverlay(const char* id, const UILayout* layout)
{
    UI::BeginOverlay(id, *layout);
}

UI_API void UI_ClearActive()
{
    UI::ClearActive();
}

UI_API void UI_BeginWorldPanel(const char* id, const float* transform, const UILayout* layout)
{
    Matrix4x4f matrix;
    std::memcpy(&matrix, transform, sizeof(matrix));

    UI::BeginWorldPanel(id, matrix, *layout);
}

UI_API void UI_SetWorldView(const float* view_projection)
{
    Matrix4x4f matrix;
    std::memcpy(&matrix, view_projection, sizeof(matrix));

    UI::SetWorldView(matrix);
}

UI_API float UI_BeginScrollView(const char* id, float height)
{
    return UI::BeginScrollView(id, height);
}

UI_API float UI_GetViewportWidth()
{
    return static_cast<float>(GetScreenExtent().x);
}

UI_API float UI_GetViewportHeight()
{
    return static_cast<float>(GetScreenExtent().y);
}

UI_API float UI_MeasureText(const char* text)
{
    const Font* font = FindFont(g_ui_theme.font);

    return font != nullptr ? MeasureText(*font, text, g_ui_theme.font_size).x : 0.0f;
}

UI_API float UI_GetTextHeight()
{
    const Font* font = FindFont(g_ui_theme.font);

    return font != nullptr ? MeasureText(*font, "", g_ui_theme.font_size).y : 0.0f;
}

UI_API void UI_EndScrollView()
{
    UI::EndScrollView();
}

UI_API void UI_SetNextSize(const UISize* width, const UISize* height)
{
    UI::SetNextSize(*width, *height);
}

// The layout C++ starts a container from, so the Lua source does not repeat its defaults.
UI_API void UI_GetDefaultLayout(UILayout* layout)
{
    *layout = UILayout();
}

UI_API bool UI_Button(const char* label)
{
    return UI::Button(label);
}

UI_API bool UI_Checkbox(const char* label, bool* value)
{
    return UI::Checkbox(label, value);
}

UI_API bool UI_SliderFloat(const char* label, float* value, float min, float max)
{
    return UI::SliderFloat(label, value, min, max);
}

// Edits the text in the buffer, which holds capacity characters with the terminator.
UI_API bool UI_InputText(const char* label, char* text, uint32_t capacity)
{
    std::string value(text);
    const bool changed = UI::InputText(label, &value);

    const size_t length = Math::Min(value.size(), static_cast<size_t>(capacity - 1));
    std::memcpy(text, value.data(), length);
    text[length] = '\0';

    return changed;
}

UI_API bool UI_TreeNode(const char* label)
{
    return UI::TreeNode(label);
}

UI_API void UI_EndTreeNode()
{
    UI::EndTreeNode();
}

// The script formats the text, so it is not a format here.
UI_API void UI_Text(const char* text)
{
    UI::Text("%s", text);
}

// Sets the color of the text the widgets declare after it, and gives back the one it replaced.
UI_API void UI_SetTextColor(const float* color, float* previous)
{
    LinearColor& text_color = g_ui_theme.text_color;

    previous[0] = text_color.R;
    previous[1] = text_color.G;
    previous[2] = text_color.B;
    previous[3] = text_color.A;

    text_color = LinearColor(color[0], color[1], color[2], color[3]);
}

UI_API uint64_t UI_SetFont(uint64_t font)
{
    return SwapTheme<u64>(g_ui_theme.font, font);
}

UI_API float UI_SetFontSize(float value)
{
    return SwapTheme(g_ui_theme.font_size, value);
}

UI_API float UI_SetBorderRadius(float value)
{
    return SwapTheme(g_ui_theme.border_radius, value);
}

UI_API float UI_SetBorderWidth(float value)
{
    return SwapTheme(g_ui_theme.border_width, value);
}

UI_API float UI_SetSpacing(float value)
{
    return SwapTheme(g_ui_theme.spacing, value);
}

UI_API float UI_SetIndent(float value)
{
    return SwapTheme(g_ui_theme.indent, value);
}

UI_API float UI_SetItemWidth(float value)
{
    return SwapTheme(g_ui_theme.item_width, value);
}

UI_API float UI_SetScrollSpeed(float value)
{
    return SwapTheme(g_ui_theme.scroll_speed, value);
}

UI_API void UI_SetWindowColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.window_color, value, previous);
}

UI_API void UI_SetTitleColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.title_color, value, previous);
}

UI_API void UI_SetBorderColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.border_color, value, previous);
}

UI_API void UI_SetFrameColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.frame_color, value, previous);
}

UI_API void UI_SetFrameHotColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.frame_hot_color, value, previous);
}

UI_API void UI_SetFrameActiveColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.frame_active_color, value, previous);
}

UI_API void UI_SetButtonColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.button_color, value, previous);
}

UI_API void UI_SetButtonHotColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.button_hot_color, value, previous);
}

UI_API void UI_SetButtonActiveColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.button_active_color, value, previous);
}

UI_API void UI_SetAccentColor(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.accent_color, value, previous);
}

UI_API void UI_SetWindowPadding(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.window_padding, value, previous);
}

UI_API void UI_SetFramePadding(const float* value, float* previous)
{
    SwapThemeVector4(g_ui_theme.frame_padding, value, previous);
}

UI_API void UI_SetWindowPosition(const float* value, float* previous)
{
    Vector2& position = g_ui_theme.window_position;

    if (previous != nullptr)
    {
        previous[0] = position.x;
        previous[1] = position.y;
    }

    position = Vector2(value[0], value[1]);
}

UI_API void UI_Image(uint64_t image, float width, float height)
{
    UI::Image(image, Vector2(width, height));
}

UI_API bool UI_Sprite(uint64_t sheet, const char* name, float width, float height)
{
    return UI::Sprite(sheet, name, Vector2(width, height));
}

UI_API void UI_ProgressBar(float fraction, const char* overlay)
{
    UI::ProgressBar(fraction, overlay);
}

UI_API void UI_Timeline(const char* label, const float* spans, uint32_t count, float length)
{
    UI::Timeline(label, std::span<const Vector2f>(reinterpret_cast<const Vector2f*>(spans), count), length);
}

UI_API void UI_PushID(const char* id)
{
    UI::PushID(id);
}

UI_API void UI_PushIDInt(int32_t id)
{
    UI::PushID(id);
}

UI_API void UI_PopID()
{
    UI::PopID();
}
}

static Vector4i ClampScissor(const Vector4i& scissor, const Vector2i& extent)
{
    const i32 left = std::clamp(scissor.x, 0, extent.x);
    const i32 top = std::clamp(scissor.y, 0, extent.y);
    const i32 right = std::clamp(scissor.x + scissor.z, left, extent.x);
    const i32 bottom = std::clamp(scissor.y + scissor.w, top, extent.y);

    return Vector4i(left, top, right - left, bottom - top);
}

void UI::SetWorldView(const Matrix4x4f& view_projection, const Graphics::Image& depth)
{
    UIContext& context = g_ui_context;
    context.has_world_view = true;
    context.world_view_projection = view_projection;
    context.world_depth = depth;
}

// Maps screen pixels from the top left to clip space (with the flipped viewport, y points up).
static Matrix4x4f MakeScreenTransform(const Vector2i& extent)
{
    Matrix4x4f transform = Matrix4x4f::Identity();
    transform.Data[0][0] = 2.0f / static_cast<float>(extent.x);
    transform.Data[1][1] = -2.0f / static_cast<float>(extent.y);
    transform.Data[3][0] = -1.0f;
    transform.Data[3][1] = 1.0f;
    return transform;
}

static void AddWorldPass(Graphics::CommandList& list, const Graphics::Image& backbuffer, const Graphics::Array<UIQuadData>& quads, const UIContext& context)
{
    struct WorldDraw
    {
        Matrix4x4f transform;
        u32 first_quad;
        u32 quad_count;
        float depth;
    };

    std::vector<WorldDraw> draws;
    draws.reserve(context.world_roots.size());

    for (const UIWorldRoot& root : context.world_roots)
    {
        if (root.quad_count == 0)
        {
            continue;
        }

        const Matrix4x4f mvp = context.world_view_projection * root.transform;
        const Vector2 center = root.node != nullptr
            ? Vector2(root.node->rect.position.x + root.node->rect.size.x * 0.5f, root.node->rect.position.y + root.node->rect.size.y * 0.5f)
            : Vector2();
        const Vector4 clip = mvp * Vector4(center.x, center.y, 0.0f, 1.0f);
        const float sort_depth = clip.w > 1e-5f ? clip.z / clip.w : FLT_MAX;

        draws.push_back({ mvp, root.first_quad, root.quad_count, sort_depth });
    }

    if (draws.empty())
    {
        return;
    }

    // Back to front (reversed-Z: smaller depth is farther) so overlapping panels blend in order.
    std::stable_sort(draws.begin(), draws.end(), [](const WorldDraw& a, const WorldDraw& b)
    {
        return a.depth < b.depth;
    });

    const Graphics::Image& depth = context.world_depth;
    const Graphics::ColorAttachment color = { backbuffer, Graphics::LoadOp::Load };
    const Graphics::DepthAttachment depth_attachment = { depth, Graphics::LoadOp::Load, Graphics::StoreOp::Store };

    Graphics::RasterPassDesc pass_desc;
    pass_desc.color_attachments = { &color, 1 };
    if (depth.IsValid())
    {
        pass_desc.depth_attachment = &depth_attachment;
    }

    list.AddRasterPass("WorldUI", pass_desc, [&](Graphics::RasterPass& pass)
    {
        for (const WorldDraw& draw : draws)
        {
            if (depth.IsValid())
            {
                UIWorldShader::Parameters parameters;
                parameters.quads = { quads, draw.first_quad };
                parameters.transform = draw.transform;
                pass.Draw<UIWorldShader>(parameters, 6, draw.quad_count);
            }
            else
            {
                UIShader::Parameters parameters;
                parameters.quads = { quads, draw.first_quad };
                parameters.transform = draw.transform;
                pass.Draw<UIShader>(parameters, 6, draw.quad_count);
            }
        }
    });
}

static void AddScreenPass(Graphics::CommandList& list, const Graphics::Image& backbuffer, const Graphics::Array<UIQuadData>& quads, const UIContext& context)
{
    const Vector2i extent(static_cast<i32>(backbuffer.width), static_cast<i32>(backbuffer.height));
    const Graphics::ColorAttachment target = { backbuffer, Graphics::LoadOp::Load };

    Graphics::RasterPassDesc pass_desc;
    pass_desc.color_attachments = { &target, 1 };

    list.AddRasterPass("UI", pass_desc, [&](Graphics::RasterPass& pass)
    {
        UIShader::Parameters parameters;
        parameters.transform = MakeScreenTransform(extent);

        for (const UIDrawBatch& batch : context.batches)
        {
            const Vector4i scissor = ClampScissor(batch.scissor, extent);

            if (batch.quad_count == 0 || scissor.z == 0 || scissor.w == 0)
            {
                continue;
            }

            parameters.quads = { quads, batch.first_quad };

            pass.SetScissor(scissor.x, scissor.y, static_cast<u32>(scissor.z), static_cast<u32>(scissor.w));
            pass.Draw<UIShader>(parameters, 6, batch.quad_count);
        }
    });
}

static void TickUIRender(float)
{
    if (!Module::IsRegistered("GraphicsModule"))
    {
        return;
    }

    const UIContext& context = g_ui_context;

    const u32 screen_quad_count = !context.batches.empty()
        ? context.batches.back().first_quad + context.batches.back().quad_count
        : 0;
    const bool has_screen = screen_quad_count > 0;
    const bool has_world = context.has_world_view && !context.world_roots.empty()
        && context.world_roots.front().first_quad < context.quads.size();

    if (!has_screen && !has_world)
    {
        return;
    }

    const u32 quad_count = has_world ? static_cast<u32>(context.quads.size()) : screen_quad_count;

    Graphics::Device device;
    const Graphics::Image backbuffer = device.Backbuffer();
    if (!backbuffer.IsValid() || backbuffer.width == 0 || backbuffer.height == 0)
    {
        return;
    }

    const Graphics::Array<UIQuadData> quads = Graphics::Malloc<UIQuadData>(device, quad_count, Graphics::MemoryUsage::Frame);
    if (!quads.IsValid())
    {
        return;
    }
    std::copy_n(context.quads.data(), quad_count, quads.host);

    Graphics::CommandList list = device.CreateCommandList();
    if (has_world)
    {
        AddWorldPass(list, backbuffer, quads, context);
    }
    if (has_screen)
    {
        AddScreenPass(list, backbuffer, quads, context);
    }
    device.Submit({ &list, 1 });
}

// Read by the console script each frame.
static CVar<float> CVarConsoleHeight("console_height", 0.4f, { 0.1f, 1.0f });
static CVar<bool> CVarConsoleTimestamps("console_timestamps", true);

// The scripts of the console and the stats overlay, which every game runs.
static constexpr const char* EngineScripts[] = { "Rocket/Scripts/Console.script", "Rocket/Scripts/StatsOverlay.script" };

// Runs the engine scripts when the VM came up before the UI, as it does in a game.
static void RunEngineScripts()
{
    if (!Module::IsRegistered("VMModule"))
    {
        return;
    }

    for (const char* path : EngineScripts)
    {
        const ScriptHandle script = AssetManager::Get().Find<Script>(path);

        if (!script.IsValid())
        {
            Log::Error("[UI] %s is not cooked, so it does not run. Cook the Rocket mount.\n", path);
            continue;
        }

        VM::RunScript(script);
    }
}

// Begins and ends the frames of the UI around the Simulation stage, and draws the world and
// screen UI over what the modules registered before it drew.
class UIModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
        AssetManager::Get().RegisterAsset<Font>();

        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 15, "UINewFrame", TickUINewFrame);
        TickScheduler::Register(TickScheduler::Stage::PostSimulation, 10, "UIEndFrame", TickUIEndFrame);

        TickScheduler::Register(TickScheduler::Stage::Render, -10, "UIRender", TickUIRender);

        RunEngineScripts();
    }

    void Shutdown() override
    {
        g_ui_context.has_world_view = false;
        g_ui_context.world_depth = {};

        TickScheduler::Unregister("UIRender");

        TickScheduler::Unregister("UIEndFrame");
        TickScheduler::Unregister("UINewFrame");
    }
};

DECLARE_MODULE(UIModule);
