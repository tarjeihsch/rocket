#pragma once

// Marks a function of the C bridge as exported from the executable, so that the FFI of
// a script finds it by name in ffi.C.
#ifndef VM_API
#if defined(_WIN32)
#define VM_API __declspec(dllexport)
#else
#define VM_API __attribute__((visibility("default")))
#endif
#endif

// The most memory the scripts can hold at once, in bytes. An allocation past it
// fails, which a script sees as an out of memory error.
#ifndef VM_MEMORY_LIMIT
#define VM_MEMORY_LIMIT (256 * 1024 * 1024)
#endif

// The heap of the scripts pools the blocks up to VM_HEAP_MAX_BLOCK bytes, in size
// classes that are multiples of VM_HEAP_GRANULARITY, which is also the alignment of
// every block. Larger blocks come from the C heap. The pooled blocks are carved from
// chunks of VM_HEAP_CHUNK_SIZE bytes.
#ifndef VM_HEAP_GRANULARITY
#define VM_HEAP_GRANULARITY 16
#endif

#ifndef VM_HEAP_MAX_BLOCK
#define VM_HEAP_MAX_BLOCK 512
#endif

#ifndef VM_HEAP_CHUNK_SIZE
#define VM_HEAP_CHUNK_SIZE (64 * 1024)
#endif
