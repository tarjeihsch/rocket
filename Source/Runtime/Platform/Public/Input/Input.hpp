#pragma once

#include <array>
#include <span>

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
        Gamepad,
    };

    // How far a trigger or the direction of a stick is pushed before it is down as a button.
    constexpr float GamepadPressPoint = 0.5f;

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

    // The gamepads read as one, as a single player holds whichever is at hand: a button is down
    // while it is down on any of them, and each stick and trigger reads from the gamepad pushing it
    // furthest. A stick or a trigger within its deadzone, which gamepad_stick_deadzone and
    // gamepad_trigger_deadzone set, is at rest, and past it the value is rescaled to start from 0.
    bool IsGamepadConnected();
    float GetGamepadAxis(GamepadAxis axis, Context context = Context::Game);

    bool IsGamepadButtonDown(GamepadButton button, Context context = Context::Game);
    bool IsGamepadButtonPressed(GamepadButton button, Context context = Context::Game);
    bool IsGamepadButtonReleased(GamepadButton button, Context context = Context::Game);

    // From 0 to 1: how far a trigger or the direction of a stick is pushed, and all or nothing for
    // the other buttons.
    float GetGamepadButtonValue(GamepadButton button, Context context = Context::Game);

    namespace Internal
    {
        // A gamepad as the platform reads it, before any deadzone.
        struct GamepadState
        {
            // By GamepadButton, from A to DpadLeft.
            std::array<bool, static_cast<size_t>(GamepadButton::DpadLeft)> buttons{};

            // By GamepadAxis.
            std::array<float, static_cast<size_t>(GamepadAxis::RightTrigger) + 1> axes{};
        };

        void PostUpdate(float delta_time);

        // Every gamepad connected, read with each pump of the messages.
        void HandleGamepads(std::span<const GamepadState> gamepads);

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