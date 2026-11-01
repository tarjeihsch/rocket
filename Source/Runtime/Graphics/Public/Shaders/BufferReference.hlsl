#ifndef GRAPHICS_BUFFER_REFERENCE_HLSL
#define GRAPHICS_BUFFER_REFERENCE_HLSL

#include <Shaders/Bindings.h>

#ifdef __spirv__
    typedef uint64_t ShaderBufferReference;

    template<typename T, uint Alignment = 4>
    T LoadBuffer(ShaderBufferReference reference, uint byte_offset = 0)
    {
        return vk::RawBufferLoad<T>(reference + byte_offset, Alignment);
    }

    template<typename T, uint Alignment = 4>
    void StoreBuffer(ShaderBufferReference reference, uint byte_offset, T value)
    {
        vk::RawBufferStore<T>(reference + byte_offset, value, Alignment);
    }
#else
    // xy = global storage-buffer index, byte offset. Indices must be uniform
    // within the wave; byte offsets may vary per lane. No address translation.
    typedef uint2 ShaderBufferReference;

    template<typename T, uint Alignment = 4>
    T LoadBuffer(ShaderBufferReference reference, uint byte_offset = 0)
    {
        RWByteAddressBuffer buffer = ResourceDescriptorHeap[RHI_BUFFER_BASE + reference.x];
        return buffer.Load<T>(reference.y + byte_offset);
    }

    template<typename T, uint Alignment = 4>
    void StoreBuffer(ShaderBufferReference reference, uint byte_offset, T value)
    {
        RWByteAddressBuffer buffer = ResourceDescriptorHeap[RHI_BUFFER_BASE + reference.x];
        buffer.Store<T>(reference.y + byte_offset, value);
    }
#endif

#endif
