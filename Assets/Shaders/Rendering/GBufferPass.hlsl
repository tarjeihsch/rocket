#ifndef RENDERING_GBUFFER_PASS_HLSL
#define RENDERING_GBUFFER_PASS_HLSL

#include <Rendering/RenderingTypes.hlsl>

struct GBufferPush
{
    GPUView* view;
    uint* vertices;
    GPUInstance* instances;
    GPUDrawRecord* records;
    GPUMaterial* materials;
};

[[vk::push_constant]] GBufferPush push;

struct GBufferVaryings
{
    float4 position : SV_Position;
    float3 normal : NORMAL;
    float4 tangent : TANGENT;
    float4 uv : TEXCOORD0;
    nointerpolation uint material : MATERIAL;
};

#endif
