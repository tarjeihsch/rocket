#include <Rendering/RenderingTypes.hlsl>

struct CullingPush
{
    GPUView* view;
    GPUInstance* instances;
    GPUDrawRecord* records;
    uint* args;
    uint* count;
    uint2 record_count;
};

[[vk::push_constant]] CullingPush push;

// One thread per draw record: the visible ones append an indexed draw, whose first instance
// carries the record to the vertex shader.
[numthreads(64, 1, 1)]
void CSMain(uint3 thread : SV_DispatchThreadID)
{
    uint index = thread.x;

    if (index >= push.record_count.x)
    {
        return;
    }

    GPUDrawRecord record = push.records[index];

    if (record.index_count == 0)
    {
        return;
    }

    GPUInstance instance = push.instances[record.instance];

    if ((instance.flags & INSTANCE_VISIBLE) == 0 || (instance.layers & push.view[0].layers) == 0)
    {
        return;
    }

    float3 center = float3(
        dot(instance.world[0].xyz, record.center) + instance.world[0].w,
        dot(instance.world[1].xyz, record.center) + instance.world[1].w,
        dot(instance.world[2].xyz, record.center) + instance.world[2].w);

    float3 extent = float3(
        dot(abs(instance.world[0].xyz), record.extent),
        dot(abs(instance.world[1].xyz), record.extent),
        dot(abs(instance.world[2].xyz), record.extent));

    for (uint plane_index = 0; plane_index < 5; ++plane_index)
    {
        float4 plane = push.view[0].frustum_planes[plane_index];

        if (dot(plane.xyz, center) + plane.w + dot(abs(plane.xyz), extent) < 0.0)
        {
            return;
        }
    }

    uint slot;
    InterlockedAdd(*push.count, 1, slot);

    uint* args = push.args + slot * DRAW_ARGS_STRIDE;
    args[0] = record.index_count;
    args[1] = 1;
    args[2] = record.first_index;
    args[3] = asuint(record.vertex_offset);
    args[4] = index;
}
