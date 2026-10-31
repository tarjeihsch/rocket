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

namespace Platform
{
    void SetThreadName(const char* P_Thread_Name);
}

// The window system: starts GLFW, pumps its message queue at the start of each
// frame, and stops GLFW at shutdown. Registered before any module that creates a
// window.
//
// It also gives the scripts the input, which reads the input of the frame as Input.hpp
// does, with the same names, as globals:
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
// Key, Button, Modifier and Context hold the values of the enums by their names, and
// modifiers are combined with bit.bor. The VM sets the input up when it starts.
class IModule* GetPlatformModule();

// Marks a function of the C bridge as exported from the executable, so that the FFI of
// a script finds it by name in ffi.C.
#ifndef INPUT_API
#if defined(_WIN32)
#define INPUT_API __declspec(dllexport)
#else
#define INPUT_API __attribute__((visibility("default")))
#endif
#endif

// The C bridge of the input module, the functions of Input.hpp that the scripts call. They are
// defined in Platform.cpp, and a key or a button that is not one of the enum is answered as one
// that is up.
extern "C"
{
    INPUT_API void Input_GetAxis2D(float* axis);
    INPUT_API void Input_GetAxis2DDelta(float* axis, uint32_t context);
    INPUT_API float Input_GetMouseWheelDelta(uint32_t context);
    INPUT_API const char* Input_GetTextInput(uint32_t context);
    INPUT_API uint32_t Input_GetModifiers(uint32_t context);
    INPUT_API bool Input_IsModifierDown(uint32_t modifiers, uint32_t context);
    INPUT_API bool Input_IsKeyDown(uint32_t key, uint32_t context);
    INPUT_API bool Input_IsButtonDown(uint32_t button, uint32_t context);
    INPUT_API bool Input_IsKeyPressed(uint32_t key, uint32_t context);
    INPUT_API bool Input_IsButtonPressed(uint32_t button, uint32_t context);
    INPUT_API bool Input_IsKeyReleased(uint32_t key, uint32_t context);
    INPUT_API bool Input_IsButtonReleased(uint32_t button, uint32_t context);
    INPUT_API bool Input_IsKeyDownWith(uint32_t key, uint32_t modifiers, uint32_t context);
    INPUT_API bool Input_IsKeyPressedWith(uint32_t key, uint32_t modifiers, uint32_t context);
    INPUT_API bool Input_IsKeyReleasedWith(uint32_t key, uint32_t modifiers, uint32_t context);
    INPUT_API bool Input_IsKeyHeldFor(uint32_t key, float seconds, uint32_t context);
    INPUT_API float Input_GetKeyHoldTime(uint32_t key, uint32_t context);
    INPUT_API bool Input_IsButtonHeldFor(uint32_t button, float seconds, uint32_t context);
    INPUT_API float Input_GetButtonHoldTime(uint32_t button, uint32_t context);
    INPUT_API void Window_CloseMainWindow();

    // Hides the device (0 the mouse, 1 the keyboard) from the contexts after the context
    // until the frame ends. A context or a device that is not one of the enum is ignored.
    INPUT_API void Input_Capture(uint32_t context, uint32_t device);
}
