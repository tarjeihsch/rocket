#ifndef UI_HLSL
#define UI_HLSL

#include <TextureReference.hlsl>

// Mirrors UIQuadKind in UITypes.h.
static const uint UI_QUAD_RECT = 0;
static const uint UI_QUAD_IMAGE = 1;
static const uint UI_QUAD_TEXT = 2;

// Mirrors UIQuadData in UITypes.h.
struct UIQuadData
{
    // x, y, width and height in pixels from the top left of the screen.
    float4 rect;

    // u, v, width and height of the part of the texture the quad shows.
    float4 uv_rect;

    // The fill of a rect, or the tint of an image or a glyph.
    float4 color;
    float4 border_color;

    ShaderTextureReference texture;

    // In the units of rect.
    float border_radius;
    float border_width;

    // The distance field range of a glyph, as a fraction of its atlas.
    float2 unit_range;

    uint kind;
    uint padding;
};

// Mirrors the parameters of UIShader and the world UI shaders in UI.cpp.
struct UIParameters
{
    // The quads of a batch or a world root, from its first.
    UIQuadData* quads;

    // Layout pixels to clip space.
    float4x4 transform;
};

[[vk::push_constant]] UIParameters parameters;

Texture2D<float4> g_textures[] : register(t0);
SamplerState g_samplers[] : register(s0);

struct UIVaryings
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;

    // The position relative to the center of the quad, in the units of its rect.
    float2 local : TEXCOORD1;

    nointerpolation uint quad : QUAD;
};

#endif
