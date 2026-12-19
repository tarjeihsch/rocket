#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <Color.h>
#include <CoreTypes.h>
#include <GraphicsTypes.h>
#include <Input/Input.hpp>
#include <Math/Matrix.h>
#include <Math/Vector.h>
#include <StaticArray.h>

#include "UIMacros.h"

// Names an element of the UI across frames: the HashName of its label seeded by
// the ID stack, or of its kind seeded by its parent and its place among the
// siblings.
using UIId = u64;

inline constexpr UIId InvalidUIId = 0;

// The layer of every overlay, above any a window gets.
inline constexpr u32 UIOverlayLayer = 0xFFFFFFFFu;

struct FontGlyph
{
    u32 unicode;
    float advance;
    float plane_bounds_left;
    float plane_bounds_bottom;
    float plane_bounds_right;
    float plane_bounds_top;
    float atlas_bounds_left;
    float atlas_bounds_bottom;
    float atlas_bounds_right;
    float atlas_bounds_top;
};

struct FontData
{
    float width = 0.0f;
    float height = 0.0f;
    float scale = 0.0f;
    float range = 0.0f;
    float line_height = 0.0f;
    float ascender = 0.0f;
    float descender = 0.0f;
    float underline_y = 0.0f;
    float underline_thickness = 0.0f;
};

// Every font is cooked with the printable ASCII characters, so a glyph is found at its code point
// minus FontFirstGlyph.
inline constexpr u32 FontFirstGlyph = 32;
inline constexpr u32 FontGlyphCount = 95;

// A cooked font is this struct as laid out in memory, so it loads with one copy.
// AssetCompiler::WriteFont writes the same layout.
struct Font
{
    // 'FONT' read as a little-endian u32: the header of a cooked font.
    static constexpr u32 AssetMagic = 0x544E4F46u;
    static constexpr u32 AssetVersion = 3;
    static constexpr std::string_view AssetName = "Font";

    // The asset ID of the atlas bitmap, which is also the key of its texture.
    u64 atlas;

    FontData data;

    FontGlyph glyphs[FontGlyphCount];

    // A loaded font is found with FindFont under the ID of its asset.
    static Task<bool> OnLoaded(u64 id, Font& font, const BulkReader& bulk);
    static void OnUnloaded(u64 id);
};

enum class UISizing : u8
{
    // Wraps the content: the text of the element, or its children.
    Fit,

    // Fits, then takes a share of the space the siblings leave along the main
    // axis of the parent, by the weight in value, and stretches across it.
    Grow,

    // value pixels.
    Fixed,

    // value times the content box of the parent, or its whole box for an
    // absolute element.
    Percent,
};

struct UISize
{
    UISizing sizing = UISizing::Fit;
    float value = 0.0f;
};

enum class UIDirection : u8
{
    Row,
    Column,
};

// Where the children go along the main axis.
enum class UIJustify : u8
{
    Start,
    Center,
    End,
    SpaceBetween,
};

// Where the children go across the main axis.
enum class UIAlign : u8
{
    Start,
    Center,
    End,
};

enum class UIPosition : u8
{
    // In the flow of the parent, then moved by the offset.
    Relative,

    // Out of the flow: the anchor of the parent meets the pivot of the element,
    // then the offset moves it.
    Absolute,
};

// What happens to the parts of the children outside the content box.
enum class UIOverflow : u8
{
    Visible,
    Clip,

    // Clips, and the mouse wheel moves the children along the main axis.
    Scroll,
};

// An axis aligned box in pixels from the top left of the screen.
struct UIRect
{
    Vector2 position;
    Vector2 size;

    bool operator==(const UIRect& other) const
    {
        return position.x == other.position.x && position.y == other.position.y && size.x == other.size.x && size.y == other.size.y;
    }
};

// How an element sizes and places itself, and lays out its children.
struct UILayout
{
    UIPosition position = UIPosition::Relative;

    UISize width;
    UISize height;

    // Absolute elements only: points of the parent and of the element, as
    // fractions of their sizes.
    Vector2 anchor;
    Vector2 pivot;

    // Pixels the element moves from where the layout put it.
    Vector2 offset;

    UIDirection direction = UIDirection::Column;
    UIJustify justify = UIJustify::Start;
    UIAlign align = UIAlign::Start;

    // Left, top, right and bottom.
    Vector4 padding;

    // Pixels between the children.
    float gap = 0.0f;

    UIOverflow overflow = UIOverflow::Visible;
};

// The look of the widgets. Colors are linear, sizes are pixels.
struct UITheme
{
    // The ID of the font asset of the text of the widgets. Graphics only finds a
    // font while it is loaded, so what owns a theme loads its font and keeps it
    // loaded.
    u64 font = 0;

    float font_size;
    LinearColor text_color;

    Vector4 window_color;
    Vector4 title_color;
    Vector4 border_color;

    // The background of checkboxes, sliders, text fields and progress bars.
    Vector4 frame_color;
    Vector4 frame_hot_color;
    Vector4 frame_active_color;

    Vector4 button_color;
    Vector4 button_hot_color;
    Vector4 button_active_color;

    // Check marks and the filled part of sliders and progress bars.
    Vector4 accent_color;

    float border_radius;
    float border_width;

    Vector4 window_padding;
    Vector4 frame_padding;

    // Between the widgets of a window, a row or a column.
    float spacing;

    // Of the children of an open tree node.
    float indent;

    // Of sliders, text fields and progress bars.
    float item_width;

    // Pixels a scroll view moves per wheel notch.
    float scroll_speed;

    // Where a window opens.
    Vector2 window_position;
};

// What a UI quad draws. The values mirror UI_QUAD_* in the shaders.
enum class UIQuadKind : u32
{
    Rect = 0,
    Image = 1,
    Text = 2
};

// One rect, image or glyph of the UI, as the shaders that draw it read it, so the
// UIQuad of those shaders has this layout.
struct UIQuadData
{
    Vector4 rect;
    Vector4 uv_rect;
    Vector4 color;
    Vector4 border_color;
    ShaderTextureReference texture;
    float border_radius;
    float border_width;
    Vector2 unit_range;
    UIQuadKind kind;
    u32 padding;
};

static_assert(offsetof(UIQuadData, texture) == 64);
static_assert(sizeof(UIQuadData) == 96);

// A run of quads that share a scissor, which are drawn as one instanced draw.
struct UIDrawBatch
{
    Vector4i scissor;
    u32 first_quad;
    u32 quad_count;
};

// An element as the UI keeps it between frames: its place in the tree, what it
// draws, and where the layout put it. The nodes are kept by the context, which
// leaves each where it is while others come and go, so the links of the tree
// point at them.
struct UINode
{
    UIId id = InvalidUIId;

    // The frame the element was last declared in.
    u32 frame = 0;

    UILayout layout;

    UINode* parent = nullptr;
    UINode* first_child = nullptr;
    UINode* next_sibling = nullptr;

    // Roots only: a root is drawn over the roots with lower layers.
    u32 layer = 0;

    // An interactive element can become hot, which also keeps the mouse from the
    // elements under it.
    bool interactive = false;

    // How far a scrolling element has moved its children, and the farthest the last
    // layout let it, which the wheel stays within.
    float scroll = 0.0f;
    float scroll_max = 0.0f;

    // Computed by the layout: the box of the element, the box its own text is
    // set in, and the part of the screen it may draw to.
    UIRect rect;
    UIRect content;
    UIRect clip;

    // What the element draws: a rect, an image and text, in that order, each only
    // while its flag is set.
    bool has_rect = false;
    bool has_image = false;
    bool has_text = false;

    Vector4 base_color;
    Vector4 border_color;
    float border_radius = 0.0f;
    float border_width = 0.0f;

    u64 image_id = 0;
    Vector4 image_uv;
    Vector4 image_tint;

    u64 font = 0;
    std::string text;
    LinearColor text_color;

    // Pixels per em.
    float text_size = 0.0f;
};

// An element whose children are being declared.
struct UIParent
{
    UINode* node;
    UIId id;
    UINode* last_child;
    u32 child_count;
};

// A root placed in the level rather than on the screen. The transform takes the
// layout, in pixels from its top left, to the level, and the quads of the root
// are the part of the draw list it is drawn from.
struct UIWorldRoot
{
    UINode* node;
    Matrix4x4f transform;
    u32 first_quad;
    u32 quad_count;
};

// The state of the UI. The UI functions declare the elements of a frame against
// it, and the frame boundaries lay them out and collect the ones no longer
// declared.
struct UIContext
{
    // The interactive element under the mouse, as drawn last frame.
    UIId hot = InvalidUIId;

    // The element being pressed, dragged or typed into. While one is active,
    // no other element becomes hot.
    UIId active = InvalidUIId;

    // The root under the mouse, which a press brings to the front if it is a
    // window.
    UINode* hot_root = nullptr;

    // The context the mouse buttons were pressed over, which keeps them until
    // they are released.
    Input::Context mouse_owner = Input::Context::Game;

    // From the window being dragged to the mouse.
    Vector2 drag_offset;

    u32 frame = 0;

    std::unordered_map<UIId, UINode> elements;

    StaticArray<UIId, UI_MAX_DEPTH> id_stack;
    StaticArray<UIParent, UI_MAX_DEPTH> parent_stack;

    // The roots declared this frame, and every element of the last layout from
    // back to front.
    std::vector<UINode*> roots;
    std::vector<UINode*> draw_order;

    // The roots placed in the level this frame. They are laid out apart from the
    // screen, so draw_order, which the mouse hits, does not hold their elements.
    std::vector<UIWorldRoot> world_roots;

    // The view and optional depth buffer the world UI pass draws world_roots against this frame.
    bool has_world_view = false;
    Matrix4x4f world_view_projection;
    Graphics::Image world_depth;

    // The draw list of the last layout, which the UI passes draw: the quads of the
    // elements of draw_order, divided by scissor into the batches of the screen UI
    // pass, and the quads of every world root, which the world UI pass draws.
    std::vector<UIQuadData> quads;
    std::vector<UIDrawBatch> batches;

    std::unordered_set<UIId> open_tree_nodes;

    // The layer the next window brought to the front gets.
    u32 next_layer = 1;

    // The size SetNextSize gave the next widget.
    UISize next_width;
    UISize next_height;
    bool has_next_size = false;
};
