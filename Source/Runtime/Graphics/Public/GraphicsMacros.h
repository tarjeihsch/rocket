#pragma once

#ifndef GRAPHICS_API
#if defined(_WIN32)
#define GRAPHICS_API __declspec(dllexport)
#else
#define GRAPHICS_API __attribute__((visibility("default")))
#endif
#endif

// The bindless tables of the RHI. Every texture takes a pair of slots: its regular view and its
// sRGB view.
#ifndef GRAPHICS_TEXTURE_SLOT_COUNT
#define GRAPHICS_TEXTURE_SLOT_COUNT 2048
#endif

#ifndef GRAPHICS_STORAGE_TEXTURE_SLOT_COUNT
#define GRAPHICS_STORAGE_TEXTURE_SLOT_COUNT 64
#endif

// Push data, per-frame buffers and the writes into buffer pools of one frame.
#ifndef GRAPHICS_FRAME_UPLOAD_CAPACITY
#define GRAPHICS_FRAME_UPLOAD_CAPACITY (16ull << 20)
#endif

// The bytes of buffer pool writes a frame makes, out of GRAPHICS_FRAME_UPLOAD_CAPACITY.
#ifndef GRAPHICS_POOL_WRITE_FRAME_BUDGET
#define GRAPHICS_POOL_WRITE_FRAME_BUDGET (8ull << 20)
#endif

// The vertices and indices the geometry pools have room for at first.
#ifndef GRAPHICS_VERTEX_POOL_CAPACITY
#define GRAPHICS_VERTEX_POOL_CAPACITY (1ull << 19)
#endif

#ifndef GRAPHICS_INDEX_POOL_CAPACITY
#define GRAPHICS_INDEX_POOL_CAPACITY (1ull << 21)
#endif

// The staging memory of asset uploads in flight. It holds the largest cooked bitmap twice over, so
// the next asset can fill its block while the last one copies.
#ifndef GRAPHICS_UPLOAD_RING_CAPACITY
#define GRAPHICS_UPLOAD_RING_CAPACITY (64ull << 21)
#endif

#ifndef GRAPHICS_UPLOAD_ALIGNMENT
#define GRAPHICS_UPLOAD_ALIGNMENT 16ull
#endif

// The batches of asset uploads the transfer queue can have in flight.
#ifndef GRAPHICS_UPLOAD_COMMAND_LIST_COUNT
#define GRAPHICS_UPLOAD_COMMAND_LIST_COUNT 3
#endif

#ifndef GRAPHICS_MAX_ANISOTROPY
#define GRAPHICS_MAX_ANISOTROPY 16.0f
#endif

// The longest side of a stat thumbnail, in pixels.
#ifndef GRAPHICS_STAT_THUMBNAIL_SIZE
#define GRAPHICS_STAT_THUMBNAIL_SIZE 320u
#endif

#ifndef GRAPHICS_HWRT_MAX_INSTANCES
#define GRAPHICS_HWRT_MAX_INSTANCES (1u << 14)
#endif
