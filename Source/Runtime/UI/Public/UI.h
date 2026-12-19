#pragma once

#include <span>
#include <string>
#include <string_view>

#include <Math/Matrix.h>
#include <Math/Vector.h>

#include "UITypes.h"

// An immediate mode UI drawn from retained nodes. The functions below are called
// every frame, from the world's systems or the Simulation stage, and declare the
// widgets of that frame: each widget finds or creates the nodes of its elements
// by ID, writes what they draw, and returns what the user did to it. The layout
// and the draw list work on those nodes, and an element that is not declared in a
// frame is destroyed at the end of it.
//
// Widgets go inside a window or a panel. A widget is hot when it is under the
// mouse, and active while it is pressed, dragged or typed into. The mouse and the
// keyboard are captured from the game while the UI uses them.
//
// A labeled widget is named by its label within the ID stack: windows, panels,
// scroll views and open tree nodes push their own ID, and PushID adds one, so the
// same label can name two widgets in two scopes. "Label##suffix" shows "Label".
namespace UI
{
    // A draggable root, drawn over the windows clicked before it, and declared
    // outside any other element. Returns false while *open is false, which leaves
    // the window and its widgets undrawn but keeps where it is. EndWindow is
    // called either way.
    bool BeginWindow(const char* title, bool* open = nullptr);
    void EndWindow();

    // Lays its widgets out side by side, or one under the other.
    void BeginRow();
    void EndRow();
    void BeginColumn();
    void EndColumn();

    // A container with a background and any layout. Outside a window, it is a
    // root placed on the screen by its anchor, pivot and offset, under the
    // windows.
    void BeginPanel(const char* id, const UILayout& layout);
    void EndPanel();

    // A panel root drawn over every window, which takes the mouse from what is
    // under it. Overlays keep the order they are declared in. Closed with EndPanel.
    void BeginOverlay(const char* id, const UILayout& layout);

    // Ends the edit of the active widget, such as a text field.
    void ClearActive();

    // A panel placed in the level instead of on the screen, which takes the same
    // widgets and is closed with EndPanel. The transform takes the layout to the
    // level: a pixel is a unit of it, so its scale is the size of a pixel in the
    // level, and the panel lies in its xy plane with y up. The layout places the
    // panel around the origin by its pivot, and sizes it by Fit or Fixed. The
    // panel is depth tested in the level and only displays: nothing in it is hot
    // or active, and a container that clips leaves out the elements wholly
    // outside it but does not cut the ones that cross its edge. Declared outside
    // any other element.
    void BeginWorldPanel(const char* id, const Matrix4x4f& transform, const UILayout& layout);

    // Sets the view-projection matrix and optional depth buffer that the UI module draws
    // this frame's world panels against, before the screen UI pass. Cleared at the start
    // of each frame. When depth is valid, panels are depth tested against it with
    // reversed-Z (GreaterOrEqual, as Math::PerspectiveInfinity produces).
    void SetWorldView(const Matrix4x4f& view_projection, const Graphics::Image& depth = {});

    // A region height pixels high that the mouse wheel scrolls. Returns how far its
    // content is scrolled, as the last layout left it, so a long list can declare only
    // the children that show.
    float BeginScrollView(const char* id, float height);
    void EndScrollView();

    // Sizes the next widget's frame (its button, track, field or bar), or the
    // next container.
    void SetNextSize(UISize width, UISize height);

    // Returns whether the button was clicked.
    bool Button(const char* label);

    // Returns whether the value was toggled.
    bool Checkbox(const char* label, bool* value);

    // Returns whether the value changed.
    bool SliderFloat(const char* label, float* value, float min, float max);

    // Returns whether the text changed. A click starts editing, and Enter, Escape
    // or a click elsewhere ends it.
    bool InputText(const char* label, std::string* text);

    // Returns whether the node is open, in which case its children are declared
    // next and closed with EndTreeNode.
    bool TreeNode(const char* label);
    void EndTreeNode();

    void Text(const char* format, ...);

    // The image of a loaded bitmap, by the ID of its asset, size pixels large.
    void Image(u64 image, Vector2 size);

    // The sprite of the name in a loaded sprite sheet, by the ID of its asset. A size of 0 on
    // one axis keeps the sprite's shape, and on both its size in pixels. Returns false, and
    // draws nothing, while the sheet is not loaded or has no such sprite.
    bool Sprite(u64 sheet, std::string_view name, Vector2 size);

    // A bar filled by fraction, showing overlay or the percentage.
    void ProgressBar(float fraction, const char* overlay = nullptr);

    // A track length long that marks when each span ran, labeled like a slider.
    void Timeline(const char* label, std::span<const Vector2> spans, float length);

    void PushID(const char* id);
    void PushID(int id);
    void PopID();
}

// Marks a function of the C bridge as exported from the executable, so that the FFI of
// a script finds it by name in ffi.C.
#ifndef UI_API
#define UI_API RK_EXPORT
#endif

// The C bridge of the ui module, the functions the scripts call through ffi.C. They are
// defined in UI.cpp, and they call the functions of the namespace as C++ does: every Begin
// is closed by its End, inside a frame.
extern "C"
{
    UI_API bool UI_BeginWindow(const char* title, bool* open);
    UI_API void UI_EndWindow();
    UI_API void UI_BeginRow();
    UI_API void UI_EndRow();
    UI_API void UI_BeginColumn();
    UI_API void UI_EndColumn();
    UI_API void UI_BeginPanel(const char* id, const UILayout* layout);
    UI_API void UI_EndPanel();
    UI_API void UI_BeginOverlay(const char* id, const UILayout* layout);
    UI_API void UI_ClearActive();
    UI_API void UI_BeginWorldPanel(const char* id, const float* transform, const UILayout* layout);
    UI_API void UI_SetWorldView(const float* view_projection);
    UI_API float UI_BeginScrollView(const char* id, float height);
    UI_API void UI_EndScrollView();
    UI_API float UI_GetViewportWidth();
    UI_API float UI_GetViewportHeight();

    // The width of text set on one line in the font and size of the theme, or 0 while the
    // font is not loaded.
    UI_API float UI_MeasureText(const char* text);

    // The height of a line of text in the font and size of the theme, or 0 while the font is
    // not loaded.
    UI_API float UI_GetTextHeight();
    UI_API void UI_SetNextSize(const UISize* width, const UISize* height);
    UI_API void UI_GetDefaultLayout(UILayout* layout);
    UI_API bool UI_Button(const char* label);
    UI_API bool UI_Checkbox(const char* label, bool* value);
    UI_API bool UI_SliderFloat(const char* label, float* value, float min, float max);
    UI_API bool UI_InputText(const char* label, char* text, uint32_t capacity);
    UI_API bool UI_TreeNode(const char* label);
    UI_API void UI_EndTreeNode();
    UI_API void UI_Text(const char* text);
    UI_API void UI_SetTextColor(const float* color, float* previous);

    // Set a variable of the theme that the widgets declared after it take, and give back the value
    // it replaced, which a script sets again to hand the theme back. A color or a padding is four
    // floats, and previous can be null.
    UI_API uint64_t UI_SetFont(uint64_t font);
    UI_API float UI_SetFontSize(float value);
    UI_API float UI_SetBorderRadius(float value);
    UI_API float UI_SetBorderWidth(float value);
    UI_API float UI_SetSpacing(float value);
    UI_API float UI_SetIndent(float value);
    UI_API float UI_SetItemWidth(float value);
    UI_API float UI_SetScrollSpeed(float value);
    UI_API void UI_SetWindowColor(const float* value, float* previous);
    UI_API void UI_SetTitleColor(const float* value, float* previous);
    UI_API void UI_SetBorderColor(const float* value, float* previous);
    UI_API void UI_SetFrameColor(const float* value, float* previous);
    UI_API void UI_SetFrameHotColor(const float* value, float* previous);
    UI_API void UI_SetFrameActiveColor(const float* value, float* previous);
    UI_API void UI_SetButtonColor(const float* value, float* previous);
    UI_API void UI_SetButtonHotColor(const float* value, float* previous);
    UI_API void UI_SetButtonActiveColor(const float* value, float* previous);
    UI_API void UI_SetAccentColor(const float* value, float* previous);
    UI_API void UI_SetWindowPadding(const float* value, float* previous);
    UI_API void UI_SetFramePadding(const float* value, float* previous);
    UI_API void UI_SetWindowPosition(const float* value, float* previous);
    UI_API void UI_Image(uint64_t image, float width, float height);
    UI_API bool UI_Sprite(uint64_t sheet, const char* name, float width, float height);
    UI_API void UI_ProgressBar(float fraction, const char* overlay);

    // The spans are count pairs of floats, each a start and an end.
    UI_API void UI_Timeline(const char* label, const float* spans, uint32_t count, float length);
    UI_API void UI_PushID(const char* id);
    UI_API void UI_PushIDInt(int32_t id);
    UI_API void UI_PopID();
}
