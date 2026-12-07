// The tables of RHI.h, laid out as VulkanRHI binds them.
#define RHI_TEXTURE_COUNT 2048
#define RHI_RW_TEXTURE_COUNT 64
#define RHI_SAMPLER_COUNT 1024

#define RHI_TEXTURE_BINDING 0
#define RHI_RW_TEXTURE_BINDING 1
#define RHI_SAMPLER_BINDING 2

// The buffers by address, and their offsets in bytes.
struct PushConstants
{
    uint* inputs[2];
    uint4* parameters;
    uint* output;
    uint texture_index;
    uint sampler_index;
    uint rw_texture_index;
    uint output_offset;
    uint input_offset;
    uint parameter_offset;
    uint mip;
    uint padding;
};

[[vk::push_constant]] ConstantBuffer<PushConstants> constants;
#ifdef RHI_READ_TEXTURE
    [[vk::binding(RHI_TEXTURE_BINDING, 0)]] Texture2D<uint> textures[RHI_TEXTURE_COUNT];
#else
    [[vk::binding(RHI_TEXTURE_BINDING, 0)]] Texture2D<float4> textures[RHI_TEXTURE_COUNT];
    [[vk::binding(RHI_SAMPLER_BINDING, 0)]] SamplerState samplers[RHI_SAMPLER_COUNT];
    [[vk::binding(RHI_RW_TEXTURE_BINDING, 0)]] RWTexture2D<uint> rw_textures[RHI_RW_TEXTURE_COUNT];
#endif

[numthreads(8, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID)
{
    const uint4 data = constants.parameters[constants.parameter_offset / 16];
    if (thread.x >= data.z * data.w)
    {
        return;
    }
    const uint2 position = uint2(thread.x % data.z, thread.x / data.z);
#ifdef RHI_READ_TEXTURE
    Texture2D<uint> texture = textures[NonUniformResourceIndex(constants.texture_index)];
    const uint value = texture.Load(int3(position, 0)) + data.x;
#else
    Texture2D<float4> texture = textures[NonUniformResourceIndex(constants.texture_index)];
    SamplerState sampler = samplers[NonUniformResourceIndex(constants.sampler_index)];
    RWTexture2D<uint> target = rw_textures[constants.rw_texture_index];

    const float2 uv = (float2(position) + 0.5f) / float2(data.z, data.w);
    const uint sampled = uint(round(texture.SampleLevel(sampler, uv, constants.mip).r * 255.0f));
    const uint input_value = constants.inputs[thread.x & 1][constants.input_offset / 4 + thread.x];
    const uint value = input_value + data.x + sampled;
    target[position] = value + data.y;
#endif
    constants.output[constants.output_offset / 4 + thread.x] = value;
    uint previous;
    InterlockedAdd(constants.output[96], 1, previous);
}
