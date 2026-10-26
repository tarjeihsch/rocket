#pragma once

#include <string>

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

    // A region height pixels high that the mouse wheel scrolls.
    void BeginScrollView(const char* id, float height);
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

    // A bar filled by fraction, showing overlay or the percentage.
    void ProgressBar(float fraction, const char* overlay = nullptr);

    void PushID(const char* id);
    void PushID(int id);
    void PopID();
}

// Begins and ends the frames of the UI around the Simulation stage.
class IModule* GetUIModule();
