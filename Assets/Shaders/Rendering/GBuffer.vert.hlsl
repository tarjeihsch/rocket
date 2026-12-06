#include <Rendering/GBufferPass.hlsl>

// The vertex shader lowers SV_VertexID without the vertex offset, so the offset is added back.
GBufferVaryings VSMain(uint vertex_id : SV_VertexID, uint first_vertex : SV_StartVertexLocation, uint first_instance : SV_StartInstanceLocation)
{
    GPUDrawRecord record = push.records[first_instance];
    GPUInstance instance = push.instances[record.instance];
    Vertex vertex = LoadVertex(push.vertices, vertex_id + first_vertex);

    float3 c0 = float3(instance.world[0].x, instance.world[1].x, instance.world[2].x);
    float3 c1 = float3(instance.world[0].y, instance.world[1].y, instance.world[2].y);
    float3 c2 = float3(instance.world[0].z, instance.world[1].z, instance.world[2].z);

    float3 position = float3(
        dot(instance.world[0], float4(vertex.position, 1.0)),
        dot(instance.world[1], float4(vertex.position, 1.0)),
        dot(instance.world[2], float4(vertex.position, 1.0)));

    // The adjugate of the world 3x3 carries normals under any scale, and a mirror flips them.
    float handedness = dot(c0, cross(c1, c2)) < 0.0 ? -1.0 : 1.0;
    float3 normal = (cross(c1, c2) * vertex.normal.x + cross(c2, c0) * vertex.normal.y + cross(c0, c1) * vertex.normal.z) * handedness;
    float3 tangent = c0 * vertex.tangent.x + c1 * vertex.tangent.y + c2 * vertex.tangent.z;

    GBufferVaryings output;
    output.position = MulColumns(push.view[0].view_projection, float4(position, 1.0));
    output.normal = normal;
    output.tangent = float4(tangent, vertex.tangent.w * handedness);
    output.uv = float4(vertex.uv0, vertex.uv1);
    output.material = record.material;
    return output;
}
