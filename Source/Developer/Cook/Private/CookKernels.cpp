#include "CookKernels.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Cook
{
    struct Double3
    {
        double x = 0.0;
        double y = 0.0;
        double z = 0.0;
    };

    static Double3 Load(const double* values, u32 index)
    {
        return { values[index * 3], values[index * 3 + 1], values[index * 3 + 2] };
    }

    static Double3 Subtract(const Double3& a, const Double3& b)
    {
        return { a.x - b.x, a.y - b.y, a.z - b.z };
    }

    static double Dot(const Double3& a, const Double3& b)
    {
        double sum = 0.0;
        sum += a.x * b.x;
        sum += a.y * b.y;
        sum += a.z * b.z;

        return sum;
    }

    static Double3 Cross(const Double3& a, const Double3& b)
    {
        return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
    }

    static Double3 Normalize(const Double3& vector)
    {
        const double length = std::sqrt(Dot(vector, vector));

        return { vector.x / length, vector.y / length, vector.z / length };
    }

    void GenerateTangents(const double* positions, const double* normals, const double* uvs, u32 vertex_count, const u32* indices, u32 index_count, double* tangents)
    {
        std::vector<Double3> tangent_sums(vertex_count);
        std::vector<Double3> bitangent_sums(vertex_count);

        for (u32 corner = 0; corner < index_count; corner += 3)
        {
            const u32 i0 = indices[corner];
            const u32 i1 = indices[corner + 1];
            const u32 i2 = indices[corner + 2];

            const Double3 e1 = Subtract(Load(positions, i1), Load(positions, i0));
            const Double3 e2 = Subtract(Load(positions, i2), Load(positions, i0));
            const double du1 = uvs[i1 * 2] - uvs[i0 * 2];
            const double du2 = uvs[i2 * 2] - uvs[i0 * 2];
            const double dv1 = uvs[i1 * 2 + 1] - uvs[i0 * 2 + 1];
            const double dv2 = uvs[i2 * 2 + 1] - uvs[i0 * 2 + 1];

            const double area = du1 * dv2 - du2 * dv1;

            if (area == 0.0)
            {
                continue;
            }

            const Double3 tangent = { (e1.x * dv2 - e2.x * dv1) / area, (e1.y * dv2 - e2.y * dv1) / area, (e1.z * dv2 - e2.z * dv1) / area };
            const Double3 bitangent = { (e2.x * du1 - e1.x * du2) / area, (e2.y * du1 - e1.y * du2) / area, (e2.z * du1 - e1.z * du2) / area };

            for (const u32 index : { i0, i1, i2 })
            {
                tangent_sums[index] = { tangent_sums[index].x + tangent.x, tangent_sums[index].y + tangent.y, tangent_sums[index].z + tangent.z };
                bitangent_sums[index] = { bitangent_sums[index].x + bitangent.x, bitangent_sums[index].y + bitangent.y, bitangent_sums[index].z + bitangent.z };
            }
        }

        for (u32 index = 0; index < vertex_count; ++index)
        {
            const Double3 normal = Load(normals, index);
            Double3 tangent = tangent_sums[index];

            const double along_normal = Dot(normal, tangent);
            tangent = { tangent.x - normal.x * along_normal, tangent.y - normal.y * along_normal, tangent.z - normal.z * along_normal };

            double sign = 1.0;

            if (Dot(tangent, tangent) == 0.0)
            {
                tangent = Cross(normal, std::abs(normal.x) < 0.9 ? Double3{ 1.0, 0.0, 0.0 } : Double3{ 0.0, 1.0, 0.0 });
            }
            else if (Dot(Cross(normal, tangent), bitangent_sums[index]) < 0.0)
            {
                sign = -1.0;
            }

            const Double3 result = Normalize(tangent);
            tangents[index * 4] = result.x;
            tangents[index * 4 + 1] = result.y;
            tangents[index * 4 + 2] = result.z;
            tangents[index * 4 + 3] = sign;
        }
    }

    static u32 ToByte(double value)
    {
        return static_cast<u32>(std::nearbyint(std::min(std::max(value, 0.0), 1.0) * 255.0));
    }

    static double LinearToSrgb(double value)
    {
        return value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
    }

    void EncodeColors(const double* colors, u32 component_count, u32 color_count, u32* packed)
    {
        for (u32 index = 0; index < color_count; ++index)
        {
            const double* color = colors + static_cast<size_t>(index) * component_count;

            const u32 r = ToByte(LinearToSrgb(std::max(color[0], 0.0)));
            const u32 g = ToByte(LinearToSrgb(std::max(color[1], 0.0)));
            const u32 b = ToByte(LinearToSrgb(std::max(color[2], 0.0)));
            const u32 a = component_count == 4 ? ToByte(color[3]) : 255;

            packed[index] = r | (g << 8) | (b << 16) | (a << 24);
        }
    }

    void BleedTransparentColor(u8* pixels, u32 width, u32 height, u32 pass_count)
    {
        const size_t texel_count = static_cast<size_t>(width) * height;

        std::vector<u8> known(texel_count);
        bool has_transparent = false;
        bool has_opaque = false;

        for (size_t texel = 0; texel < texel_count; ++texel)
        {
            known[texel] = pixels[texel * 4 + 3] > 0;
            has_transparent |= !known[texel];
            has_opaque |= known[texel] != 0;
        }

        if (!has_transparent || !has_opaque)
        {
            return;
        }

        std::vector<size_t> filled;

        for (u32 pass = 0; pass < pass_count; ++pass)
        {
            if (std::ranges::all_of(known, [](u8 texel) { return texel != 0; }))
            {
                break;
            }

            filled.clear();

            for (i64 y = 0; y < height; ++y)
            {
                for (i64 x = 0; x < width; ++x)
                {
                    const size_t texel = static_cast<size_t>(y * width + x);

                    if (known[texel])
                    {
                        continue;
                    }

                    float total[3] = {};
                    float count = 0.0f;

                    for (i64 dy = -1; dy <= 1; ++dy)
                    {
                        for (i64 dx = -1; dx <= 1; ++dx)
                        {
                            const i64 neighbor_x = x + dx;
                            const i64 neighbor_y = y + dy;

                            if ((dx == 0 && dy == 0) || neighbor_x < 0 || neighbor_x >= width || neighbor_y < 0 || neighbor_y >= height)
                            {
                                continue;
                            }

                            const size_t neighbor = static_cast<size_t>(neighbor_y * width + neighbor_x);

                            if (known[neighbor])
                            {
                                total[0] += static_cast<float>(pixels[neighbor * 4]);
                                total[1] += static_cast<float>(pixels[neighbor * 4 + 1]);
                                total[2] += static_cast<float>(pixels[neighbor * 4 + 2]);
                                count += 1.0f;
                            }
                        }
                    }

                    if (count > 0.0f)
                    {
                        for (u32 channel = 0; channel < 3; ++channel)
                        {
                            pixels[texel * 4 + channel] = static_cast<u8>(std::nearbyint(total[channel] / count));
                        }

                        filled.push_back(texel);
                    }
                }
            }

            for (const size_t texel : filled)
            {
                known[texel] = 1;
            }
        }

        u64 sums[3] = {};
        u64 known_count = 0;

        for (size_t texel = 0; texel < texel_count; ++texel)
        {
            if (known[texel])
            {
                sums[0] += pixels[texel * 4];
                sums[1] += pixels[texel * 4 + 1];
                sums[2] += pixels[texel * 4 + 2];
                ++known_count;
            }
        }

        if (known_count == texel_count)
        {
            return;
        }

        u8 mean[3] = {};

        for (u32 channel = 0; channel < 3; ++channel)
        {
            mean[channel] = static_cast<u8>(std::nearbyint(static_cast<double>(sums[channel]) / static_cast<double>(known_count)));
        }

        for (size_t texel = 0; texel < texel_count; ++texel)
        {
            if (!known[texel])
            {
                pixels[texel * 4] = mean[0];
                pixels[texel * 4 + 1] = mean[1];
                pixels[texel * 4 + 2] = mean[2];
            }
        }
    }
}
