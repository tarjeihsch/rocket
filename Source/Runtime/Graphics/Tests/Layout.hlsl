#include <TextureReference.hlsl>

// Mirrors the parameters of TestLayoutShader in GraphicsTests.cpp.
struct LayoutParameters
{
    uint first;
    uint* output;
    float3 position;
    float scalar;
    float2 pair;
    ShaderTextureReference texture;
    uint storage;
    float4 color;
    uint64_t wide;
    int offset;
    uint* input;
};

[[vk::push_constant]] LayoutParameters parameters;

[numthreads(1, 1, 1)]
void CSMain()
{
    uint* output = parameters.output;
    output[0] = parameters.first;
    output[1] = asuint(parameters.position.x);
    output[2] = asuint(parameters.position.y);
    output[3] = asuint(parameters.position.z);
    output[4] = asuint(parameters.scalar);
    output[5] = asuint(parameters.pair.x);
    output[6] = asuint(parameters.pair.y);
    output[7] = parameters.texture.texture_index;
    output[8] = parameters.texture.sampler_index;
    output[9] = parameters.storage;
    output[10] = asuint(parameters.color.x);
    output[11] = asuint(parameters.color.y);
    output[12] = asuint(parameters.color.z);
    output[13] = asuint(parameters.color.w);
    output[14] = uint(parameters.wide);
    output[15] = uint(parameters.wide >> 32);
    output[16] = asuint(parameters.offset);
    output[17] = parameters.input[1];
}
