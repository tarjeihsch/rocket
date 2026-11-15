#pragma once

#include <CoreTypes.h>

namespace Cook
{
    void GenerateTangents(const double* positions, const double* normals, const double* uvs, u32 vertex_count, const u32* indices, u32 index_count, double* tangents);

    void EncodeColors(const double* colors, u32 component_count, u32 color_count, u32* packed);

    void BleedTransparentColor(u8* pixels, u32 width, u32 height, u32 pass_count);
}
