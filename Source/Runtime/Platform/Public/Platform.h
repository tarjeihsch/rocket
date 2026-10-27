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
// It also gives the scripts the input module, which reads the input of the frame as
// Input.hpp does, with the same names:
//
//     local input = require("input")
//
//     if input.IsKeyPressed(input.Key.Space) then ... end
//     if input.IsKeyDown(input.Key.S, input.Modifier.Ctrl) then ... end
//
//     local x, y = input.GetAxis2DDelta()
//
// Where a function of Input.hpp takes a Context, the last argument of the function is
// one of input.Context, left out for input.Context.Game. The key functions that take
// modifiers are the same function with the modifiers after the key: they match those
// held and no others, and left out or nil they are ignored. The cursor is returned as
// two numbers. Key, Button, Modifier and Context hold the values of the enums by their
// names, and modifiers are combined with bit.bor. The VM may not have started when the
// module registers its input module: it loads it as it does.
class IModule* GetPlatformModule();
