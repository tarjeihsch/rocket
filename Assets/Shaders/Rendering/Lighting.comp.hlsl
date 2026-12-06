#include <Rendering/RenderingTypes.hlsl>
#include <Rendering/GBuffer.hlsl>
#include <Rendering/Lighting.hlsl>

struct LightingPush
{
    GPUView* view;
    GPULight* lights;
    uint2 gbuffer_ab;
    uint2 gbuffer_c_depth;
    uint2 scene_color;
};

[[vk::push_constant]] LightingPush push;

[[vk::image_format("rgba16f")]] RWTexture2D<float4> g_rw_textures[] : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID)
{
    GPUView view = push.view[0];

    if (thread.x >= view.width || thread.y >= view.height)
    {
        return;
    }

    int3 texel = int3(thread.xy, 0);
    float depth = g_textures[push.gbuffer_c_depth.y].Load(texel).r;

    if (depth == 0.0)
    {
        return;
    }

    Surface surface = LoadSurface(uint3(push.gbuffer_ab, push.gbuffer_c_depth.x), texel);
    float3 position = ReconstructPosition(view, thread.xy, depth);
    ShadingInput input = MakeShadingInput(surface.base_color, surface.metallic, surface.roughness, surface.normal, normalize(view.camera.xyz - position));

    float3 color = EvaluateAmbient(view, input, surface.occlusion);

    for (uint index = 0; index < view.light_count; ++index)
    {
        color += EvaluateLight(push.lights[index], input, position);
    }

    g_rw_textures[push.scene_color.x][thread.xy] += float4(color, 0.0);
}
