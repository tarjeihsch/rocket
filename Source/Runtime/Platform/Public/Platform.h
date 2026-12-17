#pragma once

#include <cstdint>
#include <vector>
#include <string>

#if defined(_WIN32)
    #include <Windows.h>
#elif defined(__APPLE__)
    #include <pthread.h>
#elif defined(__linux__)
    #include <pthread.h>
#endif

#include "Application.h"

// The platform module gives the scripts the input, which reads the input of the frame as
// Input.hpp does, with the same names, as globals:
//
//     if IsKeyPressed(Key.Space) then ... end
//     if IsKeyDown(Key.S, Modifier.Ctrl) then ... end
//
//     local x, y = GetAxis2DDelta()
//
// Where a function of Input.hpp takes a Context, the last argument of the function is
// one of Context, left out for Context.Game. The key functions that take modifiers are
// the same function with the modifiers after the key: they match those held and no
// others, and left out or nil they are ignored. The cursor is returned as two numbers.
// Key, Button, GamepadButton, GamepadAxis, Modifier, Context and Device hold the values of
// the enums by their names, and modifiers are combined with bit.bor. The VM sets the input
// up when it starts.

// The C bridge of the input module, the functions of Input.hpp that the scripts call. They are
// defined in Platform.cpp, and a key or a button that is not one of the enum is answered as one
// that is up.
extern "C"
{
    PLATFORM_API void Input_GetAxis2D(float* axis);
    PLATFORM_API void Input_GetAxis2DDelta(float* axis, uint32_t context);
    PLATFORM_API float Input_GetMouseWheelDelta(uint32_t context);
    PLATFORM_API const char* Input_GetTextInput(uint32_t context);
    PLATFORM_API uint32_t Input_GetModifiers(uint32_t context);
    PLATFORM_API bool Input_IsModifierDown(uint32_t modifiers, uint32_t context);
    PLATFORM_API bool Input_IsKeyDown(uint32_t key, uint32_t context);
    PLATFORM_API bool Input_IsButtonDown(uint32_t button, uint32_t context);
    PLATFORM_API bool Input_IsKeyPressed(uint32_t key, uint32_t context);
    PLATFORM_API bool Input_IsButtonPressed(uint32_t button, uint32_t context);
    PLATFORM_API bool Input_IsKeyReleased(uint32_t key, uint32_t context);
    PLATFORM_API bool Input_IsButtonReleased(uint32_t button, uint32_t context);
    PLATFORM_API bool Input_IsKeyDownWith(uint32_t key, uint32_t modifiers, uint32_t context);
    PLATFORM_API bool Input_IsKeyPressedWith(uint32_t key, uint32_t modifiers, uint32_t context);
    PLATFORM_API bool Input_IsKeyReleasedWith(uint32_t key, uint32_t modifiers, uint32_t context);
    PLATFORM_API bool Input_IsKeyHeldFor(uint32_t key, float seconds, uint32_t context);
    PLATFORM_API float Input_GetKeyHoldTime(uint32_t key, uint32_t context);
    PLATFORM_API bool Input_IsButtonHeldFor(uint32_t button, float seconds, uint32_t context);
    PLATFORM_API float Input_GetButtonHoldTime(uint32_t button, uint32_t context);

    // A gamepad button or axis that is not one of the enum is answered as one at rest.
    PLATFORM_API bool Input_IsGamepadConnected();
    PLATFORM_API float Input_GetGamepadAxis(uint32_t axis, uint32_t context);
    PLATFORM_API bool Input_IsGamepadButtonDown(uint32_t button, uint32_t context);
    PLATFORM_API bool Input_IsGamepadButtonPressed(uint32_t button, uint32_t context);
    PLATFORM_API bool Input_IsGamepadButtonReleased(uint32_t button, uint32_t context);
    PLATFORM_API float Input_GetGamepadButtonValue(uint32_t button, uint32_t context);

    // Hides the device (0 the mouse, 1 the keyboard, 2 the gamepads) from the contexts after the context
    // until the frame ends. A context or a device that is not one of the enum is ignored.
    PLATFORM_API void Input_Capture(uint32_t context, uint32_t device);

    // Pushes an input event, KeyDown to MouseWheel, as a window sends it, for a host with no
    // window, as the editor. The next frame reads it. Any other event is ignored, as those name
    // a window. Safe on any thread.
    PLATFORM_API void Input_PushEvent(const Event* event);
}

// The C bridge of the main window, the first window made, which the graphics module presents
// to. A host of the game library makes it and runs the frames until it should close. They are
// defined in Platform.cpp.
extern "C"
{
    // Makes a window, which is the main window unless one was made before. False when it cannot.
    PLATFORM_API bool Window_Init(const WindowCreateInfo* create_info);

    // True once the main window is asked to close, or when there is none to run the frames for.
    PLATFORM_API bool Window_ShouldCloseMainWindow();

    // Without a main window, as when the frames are rendered for the editor, there is nothing
    // to close.
    PLATFORM_API void Window_CloseMainWindow();
}
