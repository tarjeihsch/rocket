#ifndef BUFFER_REFERENCE_HLSL
#define BUFFER_REFERENCE_HLSL

// The eight bytes of ShaderBufferReference in GraphicsTypes.h: the GPU address of the data.
typedef uint2 ShaderBufferReference;

T LoadBuffer<T, let Alignment : uint = 4>(ShaderBufferReference reference, uint byte_offset = 0)
{
    return loadAligned<Alignment>((T*)(bit_cast<uint64_t>(reference) + byte_offset));
}

void StoreBuffer<T, let Alignment : uint = 4>(ShaderBufferReference reference, uint byte_offset, T value)
{
    storeAligned<Alignment>((T*)(bit_cast<uint64_t>(reference) + byte_offset), value);
}

#endif
