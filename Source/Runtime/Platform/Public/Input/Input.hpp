#pragma once

#include <CoreTypes.h>
#include <Math/Vector.h>
#include <Event.h>

namespace Input
{
    // The readers of the frame's input, in the order they read it. A context that
    // captures a device hides it from every context after it until the frame
    // ends, so a click on a button does not also turn the camera. The console
    // reads first, so the keys typed into it reach neither the UI nor the game.
    enum class Context : u8
    {
        Console,
        UI,
        Game,
    };

    enum class Device : u8
    {
        Mouse,
        Keyboard,
    };

    // The keys that change what another key means. Each stands for the left and
    // the right key of its name, and a set of them is made with |.
    enum class ModifierKey : u8
    {
        None = 0,
        Ctrl = 1 << 0,
        Shift = 1 << 1,
        Alt = 1 << 2
    };

    constexpr ModifierKey operator|(ModifierKey a, ModifierKey b)
    {
        return static_cast<ModifierKey>(static_cast<u8>(a) | static_cast<u8>(b));
    }

    // Hides the device from the contexts after this one until PostUpdate.
    void Capture(Context context, Device device);

    // The cursor is never captured: every context sees where it is.
    Vector2 GetAxis2D();
    Vector2 GetAxis2DDelta(Context context = Context::Game);

    // Vertical mouse wheel notches accumulated since the last frame. Positive is
    // wheel up, negative is wheel down.
    float GetMouseWheelDelta(Context context = Context::Game);

    // UTF-8 text typed since the last frame.
    const char* GetTextInput(Context context = Context::Game);

    // The modifiers held now.
    ModifierKey GetModifiers(Context context = Context::Game);

    // Whether every modifier of the set is held.
    bool IsModifierDown(ModifierKey modifiers, Context context = Context::Game);

    bool IsKeyDown(Key key, Context context = Context::Game);
    bool IsButtonDown(Button button, Context context = Context::Game);

    bool IsKeyPressed(Key key, Context context = Context::Game);
    bool IsButtonPressed(Button button, Context context = Context::Game);

    bool IsKeyReleased(Key key, Context context = Context::Game);
    bool IsButtonReleased(Button button, Context context = Context::Game);

    // A key with the modifiers held, and only those: Ctrl+S is not Ctrl+Shift+S.
    // The calls above ignore the modifiers.
    bool IsKeyDown(Key key, ModifierKey modifiers, Context context = Context::Game);
    bool IsKeyPressed(Key key, ModifierKey modifiers, Context context = Context::Game);
    bool IsKeyReleased(Key key, ModifierKey modifiers, Context context = Context::Game);

    bool IsKeyHeldFor(Key key, float time_in_seconds, Context context = Context::Game);
    float GetKeyHoldTime(Key key, Context context = Context::Game);

    bool IsButtonHeldFor(Button button, float time_in_seconds, Context context = Context::Game);
    float GetButtonHoldTime(Button button, Context context = Context::Game);

    namespace Internal
    {
        void PostUpdate(float delta_time);

        void HandleKeyDown(Key key, bool repeat);
        void HandleKeyUp(Key key);
        void HandleTextInput(const char* utf8);

        void HandleMoveEvent(Vector2 axis_2d);
        void HandleMoveDeltaEvent(Vector2 axis_2d);
        void HandleScrollEvent(Vector2 axis_2d);

        void HandleButtonDownEvent(Button button, bool repeat);
        void HandleButtonUpEvent(Button button);
    }
};