#ifndef RENDERING_GBUFFER_HLSL
#define RENDERING_GBUFFER_HLSL

// GBufferA: base color, occlusion. GBufferB: octahedral normal. GBufferC: metallic, roughness,
// unused, shading model.
static const float SHADING_MODEL_LIT = 1.0;

float2 SignNotZero(float2 value)
{
    return select(value >= 0.0, 1.0, -1.0);
}

// Mirrored by EncodeOctahedral and DecodeOctahedral in RenderingUtils.cpp.
float2 EncodeOctahedral(float3 normal)
{
    normal /= abs(normal.x) + abs(normal.y) + abs(normal.z);
    return normal.z >= 0.0 ? normal.xy : (1.0 - abs(normal.yx)) * SignNotZero(normal.xy);
}

float3 DecodeOctahedral(float2 encoded)
{
    float3 normal = float3(encoded, 1.0 - abs(encoded.x) - abs(encoded.y));
    float fold = saturate(-normal.z);
    normal.xy += select(normal.xy >= 0.0, -fold, fold);
    return normalize(normal);
}

struct Surface
{
    float3 base_color;
    float occlusion;
    float3 normal;
    float metallic;
    float roughness;
};

Surface LoadSurface(uint3 indices, int3 texel)
{
    float4 a = g_textures[indices.x].Load(texel);
    float2 b = g_textures[indices.y].Load(texel).xy;
    float4 c = g_textures[indices.z].Load(texel);

    Surface surface;
    surface.base_color = a.rgb;
    surface.occlusion = a.a;
    surface.normal = DecodeOctahedral(b);
    surface.metallic = c.r;
    surface.roughness = c.g;
    return surface;
}

#endif
