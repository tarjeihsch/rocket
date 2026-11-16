#ifndef GRAPHICS_STAT_THUMBNAIL_HLSL
#define GRAPHICS_STAT_THUMBNAIL_HLSL

// The compute shader that draws the thumbnail of an image of an image array stat. A game
// that shows image stats cooks it as Shaders/StatThumbnail.comp.hlsl, a file that only
// includes this one.

// Matches StatThumbnailParams in Graphics.cpp. A mask index of STAT_NO_MASK is no mask.
struct StatThumbnailParams
{
    uint source_index;
    uint mask_index;
    uint target_index;
    uint view;
    uint2 source_size;
    uint2 mask_size;
    uint2 size;
};

// The device address of the params, the one reference of the pass's user buffer.
struct StatThumbnailPush
{
    uint64_t params;
};

[[vk::push_constant]] StatThumbnailPush push;

Texture2D<float4> stat_textures[] : register(t0);
RWTexture2D<float4> stat_storage[] : register(u0);

// Matches StatImageView in Stats.h.
static const uint STAT_VIEW_COLOR = 0;
static const uint STAT_VIEW_SIGNED = 1;
static const uint STAT_VIEW_RED = 2;

static const uint STAT_NO_MASK = 0xFFFFFFFF;

float3 StatLinearToSRGB(float3 value)
{
    return select(value <= 0.0031308, value * 12.92, 1.055 * pow(value, 1.0 / 2.4) - 0.055);
}

// A pixel averages the source texels it covers that the mask says were drawn. Where few
// or none were, a checkerboard shows through, as those texels hold whatever an earlier
// frame left. The thumbnail is UNORM and read through its sRGB view, so a color is
// written encoded, and data is written as it is.
[numthreads(8, 8, 1)]
void CSMain(uint3 thread_id : SV_DispatchThreadID)
{
    StatThumbnailParams params = vk::RawBufferLoad<StatThumbnailParams>(push.params);

    if (any(thread_id.xy >= params.size))
    {
        return;
    }

    uint2 begin = thread_id.xy * params.source_size / params.size;
    uint2 end = max((thread_id.xy + 1) * params.source_size / params.size, begin + 1);

    float4 sum = 0.0;
    uint covered = 0;
    uint total = 0;

    for (uint y = begin.y; y < end.y; ++y)
    {
        for (uint x = begin.x; x < end.x; ++x)
        {
            ++total;

            if (params.mask_index != STAT_NO_MASK)
            {
                uint2 mask_texel = uint2(x, y) * params.mask_size / params.source_size;

                if (stat_textures[params.mask_index].Load(int3(mask_texel, 0)).r == 0.0)
                {
                    continue;
                }
            }

            sum += stat_textures[params.source_index].Load(int3(x, y, 0));
            ++covered;
        }
    }

    float4 texel = covered > 0 ? sum / covered : 0.0;
    float3 color;

    if (params.view == STAT_VIEW_COLOR)
    {
        color = StatLinearToSRGB(saturate(texel.rgb));
    }
    else if (params.view == STAT_VIEW_SIGNED)
    {
        color = saturate(texel.rgb * 0.5 + 0.5);
    }
    else
    {
        color = saturate(texel.r).xxx;
    }

    float checker = ((thread_id.x / 8 + thread_id.y / 8) & 1) != 0 ? 0.3 : 0.2;
    float coverage = float(covered) / float(total);

    stat_storage[params.target_index][thread_id.xy] = float4(lerp(checker.xxx, color, coverage), 1.0);
}

#endif
