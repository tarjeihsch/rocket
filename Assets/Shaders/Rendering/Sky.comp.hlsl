#include <Rendering/RenderingTypes.hlsl>
#include <Rendering/Lighting.hlsl>

struct SkyPush
{
    GPUView* view;
    uint2 depth_scene_color;
};

[[vk::push_constant]] SkyPush push;

[[vk::image_format("rgba16f")]] RWTexture2D<float4> g_rw_textures[] : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID)
{
    GPUView view = push.view[0];

    if (thread.x >= view.width || thread.y >= view.height)
    {
        return;
    }

    if (g_textures[push.depth_scene_color.x].Load(int3(thread.xy, 0)).r != 0.0)
    {
        return;
    }

    float3 direction = normalize(ReconstructPosition(view, thread.xy, 1.0) - view.camera.xyz);
    g_rw_textures[push.depth_scene_color.y][thread.xy] = float4(SkyRadiance(view, direction), 1.0);
}
