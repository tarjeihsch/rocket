#ifndef BUFFER_REFERENCE_HLSL
#define BUFFER_REFERENCE_HLSL

// Where D3D12RHI places the storage buffers in its heap, after the textures of RHI.h.
#define RHI_BUFFER_BASE (2048 + 64)

// The eight bytes of ShaderBufferReference in GraphicsTypes.h. On Vulkan they are the native
// address. On D3D12, x is the global storage-buffer index and y the byte offset, and the index
// must be uniform within the wave, while the byte offsets may vary per lane. There is no address
// translation.
typedef uint2 ShaderBufferReference;

T LoadBuffer<T, let Alignment : uint = 4>(ShaderBufferReference reference, uint byte_offset = 0)
{
    __target_switch
    {
    case spirv:
        return loadAligned<Alignment>((T*)(bit_cast<uint64_t>(reference) + byte_offset));
    default:
        RWByteAddressBuffer buffer = ResourceDescriptorHeap[RHI_BUFFER_BASE + reference.x];
        return buffer.Load<T>(reference.y + byte_offset);
    }
}

void StoreBuffer<T, let Alignment : uint = 4>(ShaderBufferReference reference, uint byte_offset, T value)
{
    __target_switch
    {
    case spirv:
        storeAligned<Alignment>((T*)(bit_cast<uint64_t>(reference) + byte_offset), value);
    default:
        RWByteAddressBuffer buffer = ResourceDescriptorHeap[RHI_BUFFER_BASE + reference.x];
        buffer.Store<T>(reference.y + byte_offset, value);
    }
}

#endif
