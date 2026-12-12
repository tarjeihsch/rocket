#include <UI/UI.hlsl>

// Every instance is one quad, drawn as 6 vertices with no vertex buffer.
static const float2 QUAD_CORNERS[6] =
{
    float2(0.0, 0.0), float2(1.0, 0.0), float2(1.0, 1.0),
    float2(0.0, 0.0), float2(1.0, 1.0), float2(0.0, 1.0)
};

UIVaryings VSMain(uint vertex_id : SV_VertexID, uint instance_id : SV_InstanceID)
{
    UIQuadData quad = parameters.quads[instance_id];

    float2 corner = QUAD_CORNERS[vertex_id];
    float2 pixel = quad.rect.xy + corner * quad.rect.zw;

    // The viewport is flipped, so clip space y points up the screen.
    UIVaryings output;
    output.position = float4(pixel * parameters.inverse_extent * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    output.uv = quad.uv_rect.xy + corner * quad.uv_rect.zw;
    output.local = (corner - 0.5) * abs(quad.rect.zw);
    output.quad = instance_id;
    return output;
}
