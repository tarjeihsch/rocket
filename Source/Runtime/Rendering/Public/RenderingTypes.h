#pragma once

#include <CoreTypes.h>
#include <GraphicsTypes.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>

#include "RenderingMacros.h"

class RenderGraph;

// +Y up, cameras look along +Z, depth is reversed (near 1, infinity 0).
namespace Rendering
{
    // Slot in the low 20 bits, generation in the high 12. 0 is none.
    struct InstanceHandle
    {
        u32 id = 0;

        bool IsValid() const
        {
            return id != 0;
        }

        bool operator==(const InstanceHandle&) const = default;
    };

    struct LightHandle
    {
        u32 id = 0;

        bool IsValid() const
        {
            return id != 0;
        }

        bool operator==(const LightHandle&) const = default;
    };

    struct ViewHandle
    {
        u32 id = 0;

        bool IsValid() const
        {
            return id != 0;
        }

        bool operator==(const ViewHandle&) const = default;
    };

    inline constexpr u32 DefaultLayer = 1u << 0;
    inline constexpr u32 AllLayers = ~0u;

    struct InstanceParams
    {
        bool visible = true;
        bool cast_shadows = true;
        u32 layers = DefaultLayer;
    };

    enum class LightType : u8
    {
        Directional,
        Point,
        Spot
    };

    // Laid out for the scripts' FFI as well.
    struct LightParams
    {
        LightType type = LightType::Point;
        Vector3 color = Vector3(1.0f, 1.0f, 1.0f);

        // Lux for a directional light, candela for point and spot lights.
        float intensity = 100.0f;

        Vector3 position;
        Vector3 direction = Vector3(0.0f, -1.0f, 0.0f);
        float range = 10.0f;

        // Half angles in radians.
        float inner_angle = 0.4f;
        float outer_angle = 0.6f;

        bool cast_shadows = false;
    };

    struct EnvironmentParams
    {
        Vector3 sky_zenith = Vector3(0.25f, 0.45f, 0.85f);
        Vector3 sky_horizon = Vector3(0.70f, 0.80f, 0.95f);
        Vector3 ground = Vector3(0.30f, 0.27f, 0.25f);

        // Nits.
        float intensity = 5000.0f;
    };

    enum class DebugView : u8
    {
        None,
        BaseColor,
        Normal,
        Metallic,
        Roughness,
        Occlusion,
        Emissive,
        Depth,
        Lighting,

        Count
    };

    enum class ViewTarget : u8
    {
        BackBuffer,
        Texture
    };

    struct ViewParams
    {
        Matrix4x4 camera = Matrix4x4::Identity();
        float vertical_fov = 1.0f;
        float near_plane = 0.1f;

        ViewTarget target = ViewTarget::BackBuffer;

        // Texture views only; BackBuffer views take the back buffer's extent.
        Vector2i extent;

        u32 layers = AllLayers;

        // EV100.
        float exposure = 15.0f;

        bool shadows = true;
        DebugView debug_view = DebugView::None;
    };

    struct ViewMatrices
    {
        Matrix4x4 view;
        Matrix4x4 projection;
        Matrix4x4 view_projection;
        Matrix4x4 inverse_view_projection;
        Vector3 position;
        Vector2i extent;
    };

    struct SceneTextures
    {
        TextureHandle depth;
        TextureHandle gbuffer_a;
        TextureHandle gbuffer_b;
        TextureHandle gbuffer_c;
        TextureHandle scene_color;
        TextureHandle target;
    };

    struct PassContext
    {
        RenderGraph* graph = nullptr;
        ViewHandle view;
        const ViewMatrices* matrices = nullptr;
        const SceneTextures* textures = nullptr;
    };
}
