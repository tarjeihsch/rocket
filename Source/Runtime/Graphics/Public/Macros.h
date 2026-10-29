#pragma once

// Frame-scoped upload storage used by built-in and custom draw commands.
#ifndef GRAPHICS_TRANSIENT_BUFFER_CAPACITY
#define GRAPHICS_TRANSIENT_BUFFER_CAPACITY (4 * 1024 * 1024)
#endif

#ifndef GRAPHICS_TRANSIENT_BUFFER_ALIGNMENT
#define GRAPHICS_TRANSIENT_BUFFER_ALIGNMENT 16
#endif
