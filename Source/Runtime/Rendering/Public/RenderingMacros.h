#pragma once

// Marks a function of the C bridge as exported from the program or library that holds it, so
// that the FFI of a script finds it by name in ffi.C.
#ifndef RENDERING_API
#if defined(_WIN32)
#define RENDERING_API __declspec(dllexport)
#else
#define RENDERING_API __attribute__((visibility("default")))
#endif
#endif

// The most instances there can be at once. The slot of an instance is in the low 20 bits of
// its handle, so it can be no more than that holds.
#ifndef RENDERING_MAX_INSTANCES
#define RENDERING_MAX_INSTANCES (1 << 20)
#endif

// The most lights there can be at once, of every type together.
#ifndef RENDERING_MAX_LIGHTS
#define RENDERING_MAX_LIGHTS 4096
#endif

// The most views there can be at once.
#ifndef RENDERING_MAX_VIEWS
#define RENDERING_MAX_VIEWS 16
#endif

// The most materials the GPU holds at once, the default material among them.
#ifndef RENDERING_MAX_MATERIALS
#define RENDERING_MAX_MATERIALS 4096
#endif

// The cascades of the shadow of a directional light, which split the view by distance.
#ifndef RENDERING_SHADOW_CASCADE_COUNT
#define RENDERING_SHADOW_CASCADE_COUNT 4
#endif
