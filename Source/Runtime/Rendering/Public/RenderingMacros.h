#pragma once

#ifndef RENDERING_API
#if defined(_WIN32)
#define RENDERING_API __declspec(dllexport)
#else
#define RENDERING_API __attribute__((visibility("default")))
#endif
#endif

// Bounded by the 20 slot bits of a handle.
#ifndef RENDERING_MAX_INSTANCES
#define RENDERING_MAX_INSTANCES (1 << 20)
#endif

#ifndef RENDERING_MAX_LIGHTS
#define RENDERING_MAX_LIGHTS 4096
#endif

#ifndef RENDERING_MAX_VIEWS
#define RENDERING_MAX_VIEWS 16
#endif

#ifndef RENDERING_MAX_MATERIALS
#define RENDERING_MAX_MATERIALS 4096
#endif

#ifndef RENDERING_SHADOW_CASCADE_COUNT
#define RENDERING_SHADOW_CASCADE_COUNT 4
#endif
