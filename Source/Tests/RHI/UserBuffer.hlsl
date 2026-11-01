#include <Shaders/BufferReference.hlsl>

struct Parameters
{
    uint bias;
    float scale;
    uint frame;
    uint reserved;
    ShaderBufferReference nested;
    uint2 padding;
};

struct PushConstants
{
    ShaderBufferReference parameters;
    ShaderBufferReference values;
    ShaderBufferReference external;
    ShaderBufferReference output;
};

#ifdef __spirv__
    [[vk::push_constant]] ConstantBuffer<PushConstants> constants;
#else
    ConstantBuffer<PushConstants> constants : register(b0);
#endif

[numthreads(16, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID)
{
    const Parameters parameters = LoadBuffer<Parameters, 8>(constants.parameters);
    const uint4 values = LoadBuffer<uint4>(constants.values, thread.x * 16);
    const uint external = LoadBuffer<uint>(constants.external, thread.x * 4);
    const uint nested = LoadBuffer<uint>(parameters.nested);
    const uint4 result = uint4(values.x + parameters.bias, uint(values.y * parameters.scale),
        external + nested, values.z + values.w + parameters.frame);
    StoreBuffer(constants.output, thread.x * 16, result);
}
