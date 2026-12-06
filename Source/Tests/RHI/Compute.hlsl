// The tables of RHI.h, laid out as VulkanRHI binds them and D3D12RHI places them in its heap.
#define RHI_TEXTURE_COUNT 2048
#define RHI_RW_TEXTURE_COUNT 64
#define RHI_BUFFER_COUNT 32
#define RHI_SAMPLER_COUNT 1024

#define RHI_TEXTURE_BASE 0
#define RHI_BUFFER_BASE (RHI_TEXTURE_COUNT + RHI_RW_TEXTURE_COUNT)

#define RHI_TEXTURE_BINDING 0
#define RHI_RW_TEXTURE_BINDING 1
#define RHI_BUFFER_BINDING 2
#define RHI_SAMPLER_BINDING 3

struct PushConstants
{
    uint buffer_index;
    uint output_index;
    uint texture_index;
    uint sampler_index;
    uint rw_texture_index;
    uint parameters_index;
    uint output_offset;
    uint input_offset;
    uint parameter_offset;
    uint mip;
};

#ifdef RHI_VULKAN
    [[vk::push_constant]] ConstantBuffer<PushConstants> constants;
    [[vk::binding(RHI_BUFFER_BINDING, 0)]] RWByteAddressBuffer buffers[RHI_BUFFER_COUNT];
    #ifdef RHI_READ_TEXTURE
        [[vk::binding(RHI_TEXTURE_BINDING, 0)]] Texture2D<uint> textures[RHI_TEXTURE_COUNT];
    #else
        [[vk::binding(RHI_TEXTURE_BINDING, 0)]] Texture2D<float4> textures[RHI_TEXTURE_COUNT];
        [[vk::binding(RHI_SAMPLER_BINDING, 0)]] SamplerState samplers[RHI_SAMPLER_COUNT];
        [[vk::binding(RHI_RW_TEXTURE_BINDING, 0)]] RWTexture2D<uint> rw_textures[RHI_RW_TEXTURE_COUNT];
    #endif
#else
    ConstantBuffer<PushConstants> constants : register(b0);
#endif

[numthreads(8, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID)
{
#ifdef RHI_VULKAN
    RWByteAddressBuffer parameters = buffers[2];
#else
    RWByteAddressBuffer parameters = ResourceDescriptorHeap[RHI_BUFFER_BASE + constants.parameters_index];
#endif
    const uint4 data = parameters.Load4(constants.parameter_offset);
    if (thread.x >= data.z * data.w)
    {
        return;
    }
    const uint2 position = uint2(thread.x % data.z, thread.x / data.z);
#ifdef RHI_VULKAN
    RWByteAddressBuffer output = buffers[RHI_BUFFER_COUNT - 1];
    #ifdef RHI_READ_TEXTURE
        Texture2D<uint> texture = textures[NonUniformResourceIndex(constants.texture_index)];
    #else
        Texture2D<float4> texture = textures[NonUniformResourceIndex(constants.texture_index)];
        SamplerState sampler = samplers[NonUniformResourceIndex(constants.sampler_index)];
        RWTexture2D<uint> target = rw_textures[constants.rw_texture_index];
    #endif
#else
    RWByteAddressBuffer output = ResourceDescriptorHeap[RHI_BUFFER_BASE + constants.output_index];
    #ifdef RHI_READ_TEXTURE
        Texture2D<uint> texture = ResourceDescriptorHeap[RHI_TEXTURE_BASE + constants.texture_index];
    #else
        RWByteAddressBuffer input = ResourceDescriptorHeap[NonUniformResourceIndex(RHI_BUFFER_BASE + constants.buffer_index + (thread.x & 1))];
        Texture2D<float4> texture = ResourceDescriptorHeap[RHI_TEXTURE_BASE + constants.texture_index];
        SamplerState sampler = SamplerDescriptorHeap[constants.sampler_index];
        RWTexture2D<uint> target = ResourceDescriptorHeap[RHI_RW_TEXTURE_BASE + constants.rw_texture_index];
    #endif
#endif

#ifdef RHI_READ_TEXTURE
    const uint value = texture.Load(int3(position, 0)) + data.x;
#else
    const float2 uv = (float2(position) + 0.5f) / float2(data.z, data.w);
    const uint sampled = uint(round(texture.SampleLevel(sampler, uv, constants.mip).r * 255.0f));
    #ifdef RHI_VULKAN
        // Vulkan's current device contract enables fixed storage-buffer lanes;
        // D3D12 additionally exercises nonuniform direct heap indexing below.
        const uint input_value = (thread.x & 1) != 0 ? buffers[1].Load(constants.input_offset + thread.x * 4) :
            buffers[0].Load(constants.input_offset + thread.x * 4);
    #else
        const uint input_value = input.Load(constants.input_offset + thread.x * 4);
    #endif
    const uint value = input_value + data.x + sampled;
    target[position] = value + data.y;
#endif
    output.Store(constants.output_offset + thread.x * 4, value);
    uint previous;
    output.InterlockedAdd(384, 1, previous);
}
