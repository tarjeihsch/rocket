#include <Rendering/RenderingTypes.hlsl>

struct TonemapPush
{
    GPUView* view;
    uint2 scene_color;
};

[[vk::push_constant]] TonemapPush push;

// AgX in Benjamin Wrensch's polynomial fit of its default contrast curve.
float3 AgXContrast(float3 x)
{
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    return 15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
}

float3 AgX(float3 color)
{
    const float3x3 inset = float3x3(
        0.842479062253094, 0.0423282422610123, 0.0423756549057051,
        0.0784335999999992, 0.878468636469772, 0.0784336,
        0.0792237451477643, 0.0791661274605434, 0.879142973793104);
    const float3x3 outset = float3x3(
        1.19687900512017, -0.0528968517574562, -0.0529716355144438,
        -0.0980208811401368, 1.15190312990417, -0.0980434501171241,
        -0.0990297440797205, -0.0989611768448433, 1.15107367264116);
    const float min_ev = -12.47393;
    const float max_ev = 4.026069;

    color = mul(max(color, 1e-10), inset);
    color = saturate((clamp(log2(color), min_ev, max_ev) - min_ev) / (max_ev - min_ev));
    color = AgXContrast(color);
    color = mul(color, outset);

    // Back to linear, which the sRGB target encodes again.
    return pow(saturate(color), 2.2);
}

float4 PSMain(float4 position : SV_Position) : SV_Target0
{
    float3 color = g_textures[push.scene_color.x].Load(int3(int2(position.xy), 0)).rgb * push.view[0].camera.w;
    return float4(AgX(color), 1.0);
}
