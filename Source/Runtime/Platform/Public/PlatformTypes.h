#pragma once

#include <CoreTypes.h>

// Marks a function of the platform module as exported from the program or library that
// holds it: a function of the C bridge, so that the FFI of a script finds it by name in
// ffi.C, or a function that a host of the game library calls.
#ifndef PLATFORM_API
#define PLATFORM_API RK_EXPORT
#endif

enum class ENativeHandleKind
{
    // App connection context
    WindowInstance,

    // Native window
    Window
};

using RNativeWindowSystemHandle = void*;
using RNativeWindowHandle = void*;

enum class ENativePlatformBackend
{
    Win32,
    X11,
    Wayland,
    Cocoa
};