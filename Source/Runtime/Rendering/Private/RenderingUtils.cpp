#include "RenderingUtils.h"

#include <algorithm>
#include <cmath>

#include <Graphics.h>
#include <Math/MathUtils.h>

namespace Rendering
{
    static Vector4f GetRow(const Matrix4x4& matrix, u32 row)
    {
        return Vector4f(
            static_cast<float>(matrix.Data[0][row]),
            static_cast<float>(matrix.Data[1][row]),
            static_cast<float>(matrix.Data[2][row]),
            static_cast<float>(matrix.Data[3][row]));
    }

    GPUInstance MakeGPUInstance(const Matrix4x4& transform, const InstanceParams& params)
    {
        GPUInstance instance;

        for (u32 row = 0; row < 3; ++row)
        {
            instance.world[row] = GetRow(transform, row);
        }

        instance.flags = (params.visible ? InstanceVisible : 0u) | (params.cast_shadows ? InstanceCastShadows : 0u);
        instance.layers = params.layers;

        return instance;
    }

    void BuildDrawRecords(const Mesh& mesh, u32 instance, std::span<const u32> slot_materials, std::vector<GPUDrawRecord>& records)
    {
        for (const Submesh& submesh : mesh.submeshes)
        {
            const Vector3 center = (submesh.aabb.min + submesh.aabb.max) * 0.5f;
            const Vector3 extent = (submesh.aabb.max - submesh.aabb.min) * 0.5f;

            GPUDrawRecord record;
            record.instance = instance;
            record.first_index = static_cast<u32>(mesh.allocation.indices.offset) + submesh.first_index;
            record.index_count = submesh.index_count;
            record.vertex_offset = static_cast<i32>(mesh.allocation.vertices.offset);
            record.center = Vector3f(static_cast<float>(center.x), static_cast<float>(center.y), static_cast<float>(center.z));
            record.extent = Vector3f(static_cast<float>(extent.x), static_cast<float>(extent.y), static_cast<float>(extent.z));
            record.material = submesh.material_slot < slot_materials.size() ? slot_materials[submesh.material_slot] : 0;

            records.push_back(record);
        }
    }

    // A map without a bitmap reads the default texture of its slot. An sRGB map reads the
    // texture's sRGB view, which sits in the slot after it.
    static bool ResolveMap(const MaterialMap& map, u64 default_key, const TextureLookup& find_texture, GPUMaterialMap& resolved)
    {
        const Texture2D* texture = map.bitmap != 0 ? find_texture(map.bitmap) : nullptr;
        const bool resident = map.bitmap == 0 || texture != nullptr;
        const bool srgb = texture != nullptr && map.color_space == ColorSpace::SRGB;

        if (texture == nullptr)
        {
            texture = find_texture(default_key);
        }

        resolved.uv_scale = map.uv_scale;
        resolved.uv_set = map.uv_set;

        if (texture != nullptr)
        {
            resolved.texture_index = texture->texture_index + (srgb ? 1u : 0u);
            resolved.sampler_index = texture->sampler_index;
        }

        return resident;
    }

    bool ResolveMaterial(const Material& material, const TextureLookup& find_texture, GPUMaterial& resolved)
    {
        const MaterialParameters& parameters = material.parameters;

        resolved.base_color = Vector4f(
            static_cast<float>(parameters.base_color.x),
            static_cast<float>(parameters.base_color.y),
            static_cast<float>(parameters.base_color.z),
            static_cast<float>(parameters.base_color.w));
        resolved.emissive = Vector3f(
            static_cast<float>(parameters.emissive.x),
            static_cast<float>(parameters.emissive.y),
            static_cast<float>(parameters.emissive.z));
        resolved.metallic = parameters.metallic;
        resolved.roughness = parameters.roughness;
        resolved.normal_scale = parameters.normal_scale;
        resolved.occlusion_strength = parameters.occlusion_strength;

        const auto map = [&](MaterialMapSlot slot) -> GPUMaterialMap&
        {
            return resolved.maps[static_cast<u32>(slot)];
        };

        bool resident = true;
        resident &= ResolveMap(material.base_color_map, DefaultTextureKey, find_texture, map(MaterialMapSlot::BaseColor));
        resident &= ResolveMap(material.metallic_roughness_map, DefaultTextureKey, find_texture, map(MaterialMapSlot::MetallicRoughness));
        resident &= ResolveMap(material.normal_map, DefaultNormalTextureKey, find_texture, map(MaterialMapSlot::Normal));
        resident &= ResolveMap(material.occlusion_map, DefaultTextureKey, find_texture, map(MaterialMapSlot::Occlusion));
        resident &= ResolveMap(material.emissive_map, DefaultTextureKey, find_texture, map(MaterialMapSlot::Emissive));

        return resident;
    }

    // Gribb-Hartmann on the rows of the view-projection, with the near plane at a depth of 1.
    FrustumPlanes ComputeFrustumPlanes(const Matrix4x4& view_projection)
    {
        const Vector4f x = GetRow(view_projection, 0);
        const Vector4f y = GetRow(view_projection, 1);
        const Vector4f z = GetRow(view_projection, 2);
        const Vector4f w = GetRow(view_projection, 3);

        const auto add = [](const Vector4f& a, const Vector4f& b)
        {
            return Vector4f(a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w);
        };

        const auto subtract = [](const Vector4f& a, const Vector4f& b)
        {
            return Vector4f(a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w);
        };

        return { add(w, x), subtract(w, x), add(w, y), subtract(w, y), subtract(w, z) };
    }

    bool IntersectsFrustum(const FrustumPlanes& planes, const Vector3f& center, const Vector3f& extent)
    {
        for (const Vector4f& plane : planes)
        {
            const float distance = plane.x * center.x + plane.y * center.y + plane.z * center.z + plane.w;
            const float radius = std::abs(plane.x) * extent.x + std::abs(plane.y) * extent.y + std::abs(plane.z) * extent.z;

            if (distance + radius < 0.0f)
            {
                return false;
            }
        }

        return true;
    }

    static float SignNotZero(float value)
    {
        return value >= 0.0f ? 1.0f : -1.0f;
    }

    Vector2f EncodeOctahedral(const Vector3f& normal)
    {
        const float sum = std::abs(normal.x) + std::abs(normal.y) + std::abs(normal.z);
        const float x = normal.x / sum;
        const float y = normal.y / sum;

        if (normal.z >= 0.0f)
        {
            return Vector2f(x, y);
        }

        return Vector2f((1.0f - std::abs(y)) * SignNotZero(x), (1.0f - std::abs(x)) * SignNotZero(y));
    }

    Vector3f DecodeOctahedral(const Vector2f& encoded)
    {
        Vector3f normal(encoded.x, encoded.y, 1.0f - std::abs(encoded.x) - std::abs(encoded.y));
        const float fold = std::clamp(-normal.z, 0.0f, 1.0f);

        normal.x += normal.x >= 0.0f ? -fold : fold;
        normal.y += normal.y >= 0.0f ? -fold : fold;

        return normal.Normalize();
    }

    ViewMatrices ComputeViewMatrices(const ViewParams& params, Vector2i extent)
    {
        const Real aspect = extent.y > 0 ? static_cast<Real>(extent.x) / static_cast<Real>(extent.y) : Real(1);

        ViewMatrices matrices;
        matrices.view = params.camera.Inverse();
        matrices.projection = Math::PerspectiveInfinity<Real>(params.vertical_fov, aspect, params.near_plane);
        matrices.view_projection = matrices.projection * matrices.view;
        matrices.inverse_view_projection = matrices.view_projection.Inverse();
        matrices.position = Vector3(params.camera.Data[3][0], params.camera.Data[3][1], params.camera.Data[3][2]);
        matrices.extent = extent;

        return matrices;
    }

    // Saturation-based exposure with a lens attenuation of 0.65, as in Frostbite.
    float ComputeExposure(float ev100)
    {
        return 1.0f / (1.2f * std::exp2(ev100));
    }

    GPULight MakeGPULight(const LightParams& params)
    {
        const float cos_inner = std::cos(params.inner_angle);
        const float cos_outer = std::cos(params.outer_angle);
        const Vector3 direction = params.direction.Normalize();

        GPULight light;
        light.color = Vector3f(
            static_cast<float>(params.color.x * params.intensity),
            static_cast<float>(params.color.y * params.intensity),
            static_cast<float>(params.color.z * params.intensity));
        light.type = static_cast<u32>(params.type);
        light.position = Vector3f(static_cast<float>(params.position.x), static_cast<float>(params.position.y), static_cast<float>(params.position.z));
        light.range = params.range;
        light.direction = Vector3f(static_cast<float>(direction.x), static_cast<float>(direction.y), static_cast<float>(direction.z));
        light.cos_outer = cos_outer;
        light.cone_scale = 1.0f / (std::max)(cos_inner - cos_outer, 1e-4f);

        return light;
    }
}
