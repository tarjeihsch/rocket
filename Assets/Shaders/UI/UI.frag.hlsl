#include <UI/UI.hlsl>

// Signed distance from a box with rounded corners centered on the origin, negative inside.
float RoundedBoxDistance(float2 position, float2 half_size, float radius)
{
    float2 corner = abs(position) - half_size + radius;
    return length(max(corner, 0.0)) + min(max(corner.x, corner.y), 0.0) - radius;
}

// Median of the three channels of a multi-channel signed distance field.
float Median(float3 value)
{
    return max(min(value.r, value.g), min(max(value.r, value.g), value.b));
}

float4 SampleQuadTexture(ShaderTextureReference texture, float2 uv)
{
    return g_textures[NonUniformResourceIndex(texture.texture_index)].Sample(g_samplers[NonUniformResourceIndex(texture.sampler_index)], uv);
}

float4 PSMain(UIVaryings input) : SV_Target0
{
    UIQuadData quad = parameters.quads[input.quad];

    // The quads of a draw differ in kind, so the derivatives are taken before the branches on it.
    float2 uv_width = max(fwidth(input.uv), 1e-6);

    float2 half_size = abs(quad.rect.zw) * 0.5;
    float radius = min(quad.border_radius, min(half_size.x, half_size.y));
    float distance = RoundedBoxDistance(input.local, half_size, radius);

    // One pixel of the screen in the units of the rect.
    float pixel = max(fwidth(distance), 1e-5);

    float4 color = quad.color;

    if (quad.kind == UI_QUAD_IMAGE)
    {
        color *= SampleQuadTexture(quad.texture, input.uv);
    }
    else if (quad.kind == UI_QUAD_TEXT)
    {
        // The number of screen pixels the distance field range covers.
        float pixel_range = max(0.5 * dot(quad.unit_range, 1.0 / uv_width), 1.0);
        float field = Median(SampleQuadTexture(quad.texture, input.uv).rgb);

        color.a *= saturate(pixel_range * (field - 0.5) + 0.5);
    }

    // The border is the band of the box within border_width of its edge.
    if (quad.border_width > 0.0)
    {
        color = lerp(color, quad.border_color, saturate(0.5 + (distance + quad.border_width) / pixel));
    }

    // The edge of the box fades out over one pixel.
    color.a *= saturate(0.5 - distance / pixel);

    return color;
}
