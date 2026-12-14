#pragma once

#ifndef GRAPHICS_API
    #if defined(_WIN32)
        #define GRAPHICS_API __declspec(dllexport)
    #else
        #define GRAPHICS_API __attribute__((visibility("default")))
    #endif
#endif

#ifndef GRAPHICS_FRAMES_IN_FLIGHT
    #define GRAPHICS_FRAMES_IN_FLIGHT 2u
#endif

#ifndef GRAPHICS_MAX_COLOR_ATTACHMENTS
    #define GRAPHICS_MAX_COLOR_ATTACHMENTS 8u
#endif

#ifndef GRAPHICS_PUSH_CONSTANT_SIZE
    #define GRAPHICS_PUSH_CONSTANT_SIZE 128u
#endif

#ifndef GRAPHICS_TEXTURE_SLOT_COUNT
    #define GRAPHICS_TEXTURE_SLOT_COUNT 16384u
#endif

#ifndef GRAPHICS_STORAGE_TEXTURE_SLOT_COUNT
    #define GRAPHICS_STORAGE_TEXTURE_SLOT_COUNT 1024u
#endif

#ifndef GRAPHICS_MAX_ANISOTROPY
    #define GRAPHICS_MAX_ANISOTROPY 16.0f
#endif

// The host memory uploads stage their data in, reused once the copies are done. An upload
// that does not fit gets staging of its own.
#ifndef GRAPHICS_UPLOAD_RING_SIZE
    #define GRAPHICS_UPLOAD_RING_SIZE (64ull * 1024 * 1024)
#endif

// The staged bytes the copy queue is given each frame. A frame that uploads more spreads its
// uploads over the frames after it, unless a list uses them first.
#ifndef GRAPHICS_UPLOAD_BUDGET
    #define GRAPHICS_UPLOAD_BUDGET (32ull * 1024 * 1024)
#endif

// The ring frame arrays come from. A frame that needs more gets buffers of its own for the rest.
#ifndef GRAPHICS_FRAME_RING_SIZE
    #define GRAPHICS_FRAME_RING_SIZE (16ull * 1024 * 1024)
#endif

// The passes of a frame the GPU stats time. Passes past it are not shown.
#ifndef GRAPHICS_MAX_TIMED_PASSES
    #define GRAPHICS_MAX_TIMED_PASSES 64u
#endif

#ifndef GRAPHICS_HEADLESS_WIDTH
    #define GRAPHICS_HEADLESS_WIDTH 1280u
#endif

#ifndef GRAPHICS_HEADLESS_HEIGHT
    #define GRAPHICS_HEADLESS_HEIGHT 720u
#endif
