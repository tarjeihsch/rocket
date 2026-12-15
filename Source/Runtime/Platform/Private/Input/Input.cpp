#include "Input/Input.hpp"

#include <algorithm>
#include <bitset>
#include <array>
#include <string>

std::bitset<255> g_current_key_state_data;
std::bitset<255> g_previous_key_state_data;
std::bitset<8> g_current_button_state_data;
std::bitset<8> g_previous_button_state_data;

std::array<float, 255> g_key_hold_times{};
std::array<float, 8> g_button_hold_times{};

Vector2 g_current_mouse_position;
Vector2 g_delta_mouse_position;
float g_mouse_wheel_delta;
std::string g_text_input;

// For each device, the first context that captured it this frame. Game reads
// last, so a device it holds is hidden from nobody.
std::array<Input::Context, 2> g_device_captures = { Input::Context::Game, Input::Context::Game };

namespace Input::Internal
{
    void HandleKeyDown(Key key, bool repeat)
    {
        g_current_key_state_data[static_cast<uint8_t>(key)] = true;
    }

    void HandleKeyUp(Key key)
    {
        g_current_key_state_data[static_cast<uint8_t>(key)] = false;
    }

    void HandleTextInput(const char* utf8)
    {
        g_text_input += utf8;
    }

    void HandleButtonDownEvent(Button button, bool repeat)
    {
        g_current_button_state_data[static_cast<uint8_t>(button)] = true;
    }

    void HandleButtonUpEvent(Button button)
    {
        g_current_button_state_data[static_cast<uint8_t>(button)] = false;
    }

    void PostUpdate(float delta_time)
    {
        // A key that is down has been held for the frames that ended with it down.
        for (size_t idx = 0; idx < g_key_hold_times.size(); ++idx)
        {
            g_key_hold_times[idx] = g_current_key_state_data[idx] ? g_key_hold_times[idx] + delta_time : 0.0f;
        }

        // And so has a button.
        for (size_t idx = 0; idx < g_button_hold_times.size(); ++idx)
        {
            g_button_hold_times[idx] = g_current_button_state_data[idx] ? g_button_hold_times[idx] + delta_time : 0.0f;
        }

        g_delta_mouse_position = {};
        g_mouse_wheel_delta = 0.0f;
        g_text_input.clear();
        g_previous_key_state_data = g_current_key_state_data;
        g_previous_button_state_data = g_current_button_state_data;
        g_device_captures.fill(Input::Context::Game);
    }

    void HandleMoveEvent(Vector2 axis_2d)
    {
        g_current_mouse_position = axis_2d;
    }

    // The mouse may move more than once in a frame, so the delta of the frame is the sum.
    void HandleMoveDeltaEvent(Vector2 axis_2d)
    {
        g_delta_mouse_position.x += axis_2d.x;
        g_delta_mouse_position.y += axis_2d.y;
    }

    void HandleScrollEvent(Vector2 axis_2d)
    {
        g_mouse_wheel_delta += axis_2d.y;
    }
}

static bool CanRead(Input::Context context, Input::Device device)
{
    return context <= g_device_captures[static_cast<uint8_t>(device)];
}

void Input::Capture(Context context, Device device)
{
    Context& capture = g_device_captures[static_cast<uint8_t>(device)];
    capture = Math::Min(capture, context);
}

Vector2 Input::GetAxis2D()
{
    return g_current_mouse_position;
}

Vector2 Input::GetAxis2DDelta(Context context)
{
    return CanRead(context, Device::Mouse) ? g_delta_mouse_position : Vector2();
}

float Input::GetMouseWheelDelta(Context context)
{
    return CanRead(context, Device::Mouse) ? g_mouse_wheel_delta : 0.0f;
}

const char* Input::GetTextInput(Context context)
{
    return CanRead(context, Device::Keyboard) ? g_text_input.c_str() : "";
}

Input::ModifierKey Input::GetModifiers(Context context)
{
    ModifierKey modifiers = ModifierKey::None;

    if (IsKeyDown(Key::LeftCtrl, context) || IsKeyDown(Key::RightCtrl, context))
    {
        modifiers = modifiers | ModifierKey::Ctrl;
    }

    if (IsKeyDown(Key::LeftShift, context) || IsKeyDown(Key::RightShift, context))
    {
        modifiers = modifiers | ModifierKey::Shift;
    }

    if (IsKeyDown(Key::LeftAlt, context) || IsKeyDown(Key::RightAlt, context))
    {
        modifiers = modifiers | ModifierKey::Alt;
    }

    return modifiers;
}

bool Input::IsModifierDown(ModifierKey modifiers, Context context)
{
    const uint8_t required = static_cast<uint8_t>(modifiers);

    return (static_cast<uint8_t>(GetModifiers(context)) & required) == required;
}

bool Input::IsKeyDown(Key key, Context context)
{
    return CanRead(context, Device::Keyboard) && g_current_key_state_data.test(static_cast<uint8_t>(key));
}

bool Input::IsButtonDown(Button button, Context context)
{
    return CanRead(context, Device::Mouse) && g_current_button_state_data.test(static_cast<uint8_t>(button));
}

// True only on the exact frame the key was pressed down
bool Input::IsKeyPressed(Key key, Context context)
{
    uint8_t idx = static_cast<uint8_t>(key);
    return CanRead(context, Device::Keyboard) && g_current_key_state_data[idx] && !g_previous_key_state_data[idx];
}

bool Input::IsButtonPressed(Button button, Context context)
{
    uint8_t idx = static_cast<uint8_t>(button);
    return CanRead(context, Device::Mouse) && g_current_button_state_data[idx] && !g_previous_button_state_data[idx];
}

// True only on the exact frame the key was let go
bool Input::IsKeyReleased(Key key, Context context)
{
    uint8_t idx = static_cast<uint8_t>(key);
    return CanRead(context, Device::Keyboard) && !g_current_key_state_data[idx] && g_previous_key_state_data[idx];
}

bool Input::IsButtonReleased(Button button, Context context)
{
    uint8_t idx = static_cast<uint8_t>(button);
    return CanRead(context, Device::Mouse) && !g_current_button_state_data[idx] && g_previous_button_state_data[idx];
}

bool Input::IsKeyDown(Key key, ModifierKey modifiers, Context context)
{
    return IsKeyDown(key, context) && GetModifiers(context) == modifiers;
}

bool Input::IsKeyPressed(Key key, ModifierKey modifiers, Context context)
{
    return IsKeyPressed(key, context) && GetModifiers(context) == modifiers;
}

bool Input::IsKeyReleased(Key key, ModifierKey modifiers, Context context)
{
    return IsKeyReleased(key, context) && GetModifiers(context) == modifiers;
}

bool Input::IsKeyHeldFor(Key key, float time_in_seconds, Context context)
{
    uint8_t idx = static_cast<uint8_t>(key);
    return CanRead(context, Device::Keyboard) && g_current_key_state_data[idx] && (g_key_hold_times[idx] >= time_in_seconds);
}

float Input::GetKeyHoldTime(Key key, Context context)
{
    uint8_t idx = static_cast<uint8_t>(key);
    return CanRead(context, Device::Keyboard) && g_current_key_state_data[idx] ? g_key_hold_times[idx] : 0.0f;
}

bool Input::IsButtonHeldFor(Button button, float time_in_seconds, Context context)
{
    uint8_t idx = static_cast<uint8_t>(button);
    return CanRead(context, Device::Mouse) && g_current_button_state_data[idx] && (g_button_hold_times[idx] >= time_in_seconds);
}

float Input::GetButtonHoldTime(Button button, Context context)
{
    uint8_t idx = static_cast<uint8_t>(button);
    return CanRead(context, Device::Mouse) && g_current_button_state_data[idx] ? g_button_hold_times[idx] : 0.0f;
}