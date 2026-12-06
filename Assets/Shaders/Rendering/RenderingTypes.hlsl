#ifndef RENDERING_TYPES_HLSL
#define RENDERING_TYPES_HLSL

// Mirrors the GPU structs of RenderingUtils.h. No float3 is followed by another vector, so std430
// and scalar layouts agree.

static const uint INSTANCE_VISIBLE = 1u << 0;
static const uint INSTANCE_CAST_SHADOWS = 1u << 1;

struct GPUInstance
{
    float4 world[3];
    uint flags;
    uint layers;
    uint2 padding;
};

struct GPUDrawRecord
{
    uint instance;
    uint first_index;
    uint index_count;
    int vertex_offset;
    float3 center;
    uint material;
    float3 extent;
    uint padding;
};

// VkDrawIndexedIndirectCommand, in uints.
static const uint DRAW_ARGS_STRIDE = 5;

static const uint MAP_BASE_COLOR = 0;
static const uint MAP_METALLIC_ROUGHNESS = 1;
static const uint MAP_NORMAL = 2;
static const uint MAP_OCCLUSION = 3;
static const uint MAP_EMISSIVE = 4;

struct GPUMaterialMap
{
    uint texture_index;
    uint sampler_index;
    float uv_scale;
    uint uv_set;
};

struct GPUMaterial
{
    float4 base_color;
    float3 emissive;
    float metallic;
    float roughness;
    float normal_scale;
    float occlusion_strength;
    uint padding;
    GPUMaterialMap maps[5];
};

static const uint LIGHT_DIRECTIONAL = 0;
static const uint LIGHT_POINT = 1;
static const uint LIGHT_SPOT = 2;

struct GPULight
{
    float3 color;
    uint type;
    float3 position;
    float range;
    float3 direction;
    float padding0;
    float cos_outer;
    float cone_scale;
    float2 padding1;
};

struct GPUView
{
    float4 view_projection[4];
    float4 inverse_view_projection[4];
    float4 frustum_planes[5];
    float4 camera;
    float4 sky_zenith;
    float4 sky_horizon;
    float4 ground;
    uint width;
    uint height;
    uint layers;
    uint light_count;
};

// Vertex in GraphicsTypes.h: 15 uints, read one by one so its packing needs no layout rules.
static const uint VERTEX_STRIDE = 15;

struct Vertex
{
    float3 position;
    float3 normal;
    float2 uv0;
    float2 uv1;
    float4 tangent;
};

Vertex LoadVertex(uint* vertices, uint index)
{
    uint* data = vertices + index * VERTEX_STRIDE;

    Vertex vertex;
    vertex.position = asfloat(uint3(data[0], data[1], data[2]));
    vertex.normal = asfloat(uint3(data[3], data[4], data[5]));
    vertex.uv0 = asfloat(uint2(data[7], data[8]));
    vertex.uv1 = asfloat(uint2(data[9], data[10]));
    vertex.tangent = asfloat(uint4(data[11], data[12], data[13], data[14]));
    return vertex;
}

// Matrices are stored as their columns, as Matrix4x4 lays them out.
float4 MulColumns(float4 columns[4], float4 value)
{
    return columns[0] * value.x + columns[1] * value.y + columns[2] * value.z + columns[3] * value.w;
}

// The world position of a pixel center at a depth.
float3 ReconstructPosition(GPUView view, uint2 pixel, float depth)
{
    float2 ndc = float2((pixel.x + 0.5) / view.width * 2.0 - 1.0, 1.0 - (pixel.y + 0.5) / view.height * 2.0);
    float4 position = MulColumns(view.inverse_view_projection, float4(ndc, depth, 1.0));
    return position.xyz / position.w;
}

Texture2D<float4> g_textures[] : register(t0);
SamplerState g_samplers[] : register(s0);

#endif
