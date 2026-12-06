#undef NDEBUG

#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

#include <Graphics.h>
#include <Math/MathUtils.h>

#include <RenderingUtils.h>

using namespace Rendering;

namespace
{
    bool Near(float a, float b, float tolerance = 1e-5f)
    {
        return std::abs(a - b) <= tolerance;
    }

    void CheckHandles()
    {
        assert(GetHandleSlot(PackHandle(5, 7)) == 5);
        assert(GetHandleGeneration(PackHandle(5, 7)) == 7);
        assert(GetHandleSlot(PackHandle(HandleSlotMask, HandleGenerationMask)) == HandleSlotMask);

        SlotMap<std::string> map(2);

        const u32 a = map.Add("a");
        const u32 b = map.Add("b");
        assert(a != 0 && b != 0 && a != b);
        assert(map.Add("c") == 0);
        assert(map.GetCount() == 2);
        assert(*map.Find(a) == "a" && *map.Find(b) == "b");

        assert(map.Remove(a));
        assert(!map.Remove(a));
        assert(map.Find(a) == nullptr);

        // The slot comes back with a new generation, so the old handle stays dead.
        const u32 c = map.Add("c");
        assert(GetHandleSlot(c) == GetHandleSlot(a) && c != a);
        assert(map.Find(a) == nullptr && *map.Find(c) == "c");
        assert(map.Find(0) == nullptr);

        u32 visited = 0;
        map.ForEach([&](u32 id, std::string& value) { assert(*map.Find(id) == value); ++visited; });
        assert(visited == 2);
    }

    void CheckDrawRecords()
    {
        Mesh mesh;
        mesh.allocation.vertices = { 100, 24, 0 };
        mesh.allocation.indices = { 500, 72, 0 };
        mesh.submeshes =
        {
            { 0, 36, { Vector3(-1.0f, -1.0f, -1.0f), Vector3(1.0f, 1.0f, 1.0f) }, 1 },
            { 36, 36, { Vector3(0.0f, 2.0f, 4.0f), Vector3(2.0f, 4.0f, 8.0f) }, 0 }
        };

        const u32 materials[] = { 7, 9 };
        std::vector<GPUDrawRecord> records;
        BuildDrawRecords(mesh, 3, materials, records);

        assert(records.size() == 2);
        assert(records[0].instance == 3 && records[0].first_index == 500 && records[0].index_count == 36);
        assert(records[0].vertex_offset == 100 && records[0].material == 9);
        assert(records[1].first_index == 536 && records[1].material == 7);
        assert(Near(records[1].center.x, 1.0f) && Near(records[1].center.y, 3.0f) && Near(records[1].center.z, 6.0f));
        assert(Near(records[1].extent.x, 1.0f) && Near(records[1].extent.y, 1.0f) && Near(records[1].extent.z, 2.0f));
    }

    void CheckOctahedral()
    {
        const Vector3f axes[] =
        {
            Vector3f(1.0f, 0.0f, 0.0f), Vector3f(-1.0f, 0.0f, 0.0f),
            Vector3f(0.0f, 1.0f, 0.0f), Vector3f(0.0f, -1.0f, 0.0f),
            Vector3f(0.0f, 0.0f, 1.0f), Vector3f(0.0f, 0.0f, -1.0f)
        };

        for (const Vector3f& axis : axes)
        {
            const Vector3f decoded = DecodeOctahedral(EncodeOctahedral(axis));
            assert(Near(decoded.x, axis.x) && Near(decoded.y, axis.y) && Near(decoded.z, axis.z));
        }

        for (u32 index = 0; index < 1000; ++index)
        {
            const float theta = std::acos(1.0f - 2.0f * (index + 0.5f) / 1000.0f);
            const float phi = index * 2.39996323f;
            const Vector3f normal(std::sin(theta) * std::cos(phi), std::sin(theta) * std::sin(phi), std::cos(theta));
            const Vector3f decoded = DecodeOctahedral(EncodeOctahedral(normal));

            assert(Near(decoded.x, normal.x, 1e-4f) && Near(decoded.y, normal.y, 1e-4f) && Near(decoded.z, normal.z, 1e-4f));
        }
    }

    void CheckMaterialResolution()
    {
        Texture2D white;
        white.texture_index = 10;
        white.sampler_index = 1;

        Texture2D flat;
        flat.texture_index = 12;
        flat.sampler_index = 2;

        Texture2D bitmap;
        bitmap.texture_index = 20;
        bitmap.sampler_index = 3;

        bool resident = false;

        const TextureLookup find = [&](u64 key) -> const Texture2D*
        {
            if (key == DefaultTextureKey) return &white;
            if (key == DefaultNormalTextureKey) return &flat;
            if (key == 42 && resident) return &bitmap;
            return nullptr;
        };

        Material material = DefaultMaterial;
        material.base_color_map = { 42, 2.0f, 1, ColorSpace::SRGB };

        GPUMaterial resolved;
        assert(!ResolveMaterial(material, find, resolved));

        const GPUMaterialMap& base = resolved.maps[static_cast<u32>(MaterialMapSlot::BaseColor)];
        const GPUMaterialMap& normal = resolved.maps[static_cast<u32>(MaterialMapSlot::Normal)];
        assert(base.texture_index == 10 && base.sampler_index == 1 && base.uv_set == 1 && Near(base.uv_scale, 2.0f));
        assert(normal.texture_index == 12 && normal.sampler_index == 2);
        assert(Near(resolved.roughness, 0.5f) && Near(resolved.base_color.x, 1.0f));

        // The sRGB view sits in the slot after the texture.
        resident = true;
        assert(ResolveMaterial(material, find, resolved));
        assert(resolved.maps[static_cast<u32>(MaterialMapSlot::BaseColor)].texture_index == 21);
        assert(resolved.maps[static_cast<u32>(MaterialMapSlot::BaseColor)].sampler_index == 3);
    }

    void CheckFrustum()
    {
        ViewParams params;
        params.vertical_fov = 1.5707963f;
        params.near_plane = 0.1f;

        const ViewMatrices matrices = ComputeViewMatrices(params, Vector2i(100, 100));
        const FrustumPlanes planes = ComputeFrustumPlanes(matrices.view_projection);
        const Vector3f unit(0.5f, 0.5f, 0.5f);

        assert(IntersectsFrustum(planes, Vector3f(0.0f, 0.0f, 5.0f), unit));
        assert(IntersectsFrustum(planes, Vector3f(0.0f, 0.0f, 10000.0f), unit));
        assert(!IntersectsFrustum(planes, Vector3f(0.0f, 0.0f, -5.0f), unit));
        assert(!IntersectsFrustum(planes, Vector3f(20.0f, 0.0f, 5.0f), unit));
        assert(!IntersectsFrustum(planes, Vector3f(0.0f, -20.0f, 5.0f), unit));

        // A box around the camera crosses the near plane.
        assert(IntersectsFrustum(planes, Vector3f(0.0f, 0.0f, 0.0f), unit));

        // A 90 degree frustum reaches x = z at the edge.
        assert(IntersectsFrustum(planes, Vector3f(5.4f, 0.0f, 5.0f), unit));
        assert(!IntersectsFrustum(planes, Vector3f(6.2f, 0.0f, 5.0f), unit));
    }

    void CheckViewAndInstance()
    {
        ViewParams params;
        params.camera = Matrix4x4::Translate(Vector3(1.0f, 2.0f, 3.0f));

        const ViewMatrices matrices = ComputeViewMatrices(params, Vector2i(200, 100));
        assert(Near(matrices.position.x, 1.0f) && Near(matrices.position.y, 2.0f) && Near(matrices.position.z, 3.0f));

        // Reverse-Z: the near plane is at a depth of 1.
        const Vector4 near_point = matrices.view_projection * Vector4(1.0f, 2.0f, 3.0f + params.near_plane, 1.0f);
        assert(Near(near_point.z / near_point.w, 1.0f));

        assert(Near(ComputeExposure(0.0f), 1.0f / 1.2f));

        InstanceParams instance_params;
        instance_params.visible = false;
        instance_params.layers = 6;

        const GPUInstance instance = MakeGPUInstance(Matrix4x4::Translate(Vector3(4.0f, 5.0f, 6.0f)) * Matrix4x4::Scale(Vector3(2.0f, 2.0f, 2.0f)), instance_params);
        assert(Near(instance.world[0].x, 2.0f) && Near(instance.world[0].w, 4.0f));
        assert(Near(instance.world[1].y, 2.0f) && Near(instance.world[1].w, 5.0f));
        assert(Near(instance.world[2].z, 2.0f) && Near(instance.world[2].w, 6.0f));
        assert(instance.flags == InstanceCastShadows && instance.layers == 6);
    }
}

int main()
{
    CheckHandles();
    CheckDrawRecords();
    CheckOctahedral();
    CheckMaterialResolution();
    CheckFrustum();
    CheckViewAndInstance();

    std::printf("Rendering tests passed\n");
    return 0;
}
