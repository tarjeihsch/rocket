#pragma once

#include <CoreTypes.h>
#include <GraphicsTypes.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>

#include "RenderingMacros.h"

class RenderGraph;

// The world the renderer draws is +Y up, and a camera looks along its +Z, as
// Math::PerspectiveInfinity projects. Depth is reversed: the near plane is 1 and infinity 0.
namespace Rendering
{
    // Names an instance of a model in the scene. It is a plain ID, so it can live in a
    // component. The slot of the instance is in the low 20 bits and its generation in the high
    // ones, so the handle of an instance that was destroyed never names the instance that reuses
    // its slot. 0 is no instance.
    struct InstanceHandle
    {
        u32 id = 0;

        bool IsValid() const
        {
            return id != 0;
        }

        bool operator==(const InstanceHandle&) const = default;
    };

    // Names a light in the scene, as InstanceHandle names an instance.
    struct LightHandle
    {
        u32 id = 0;

        bool IsValid() const
        {
            return id != 0;
        }

        bool operator==(const LightHandle&) const = default;
    };

    // Names a view of the scene, as InstanceHandle names an instance.
    struct ViewHandle
    {
        u32 id = 0;

        bool IsValid() const
        {
            return id != 0;
        }

        bool operator==(const ViewHandle&) const = default;
    };

    // The layers an instance is in and a view draws, one bit each. An instance is drawn in a
    // view when they share a layer, so a view can leave out what another view shows.
    inline constexpr u32 DefaultLayer = 1u << 0;
    inline constexpr u32 AllLayers = ~0u;

    // How an instance is drawn, besides its model and where it is.
    struct InstanceParams
    {
        bool visible = true;
        bool cast_shadows = true;
        u32 layers = DefaultLayer;
    };

    enum class LightType : u8
    {
        // Lights the whole scene from one direction, as the sun does. Its position is not used.
        Directional,

        // Lights every way from its position, out to its range.
        Point,

        // Lights a cone along its direction from its position, out to its range.
        Spot
    };

    // A light, in physical units, which the exposure of a view brings to the screen. The
    // scripts lay it out the same way, which Rendering.cpp checks.
    struct LightParams
    {
        LightType type = LightType::Point;

        // Linear RGB, which the intensity scales.
        Vector3 color = Vector3(1.0f, 1.0f, 1.0f);

        // The illuminance of a directional light, in lux, or the luminous intensity of a point
        // or spot light, in candela.
        float intensity = 100.0f;

        Vector3 position;

        // The unit direction the light travels in, for a directional or spot light.
        Vector3 direction = Vector3(0.0f, -1.0f, 0.0f);

        // How far a point or spot light reaches, past which it lights nothing.
        float range = 10.0f;

        // The half angles of a spot light's cone, in radians: full inside the inner one, and
        // fading to nothing at the outer one.
        float inner_angle = 0.4f;
        float outer_angle = 0.6f;

        bool cast_shadows = false;
    };

    // The light that reaches every surface from all around, before any light of the scene: a
    // sky above and the ground below, in linear RGB, which intensity scales into luminance in
    // nits. The sky is drawn where nothing else is.
    struct EnvironmentParams
    {
        Vector3 sky_zenith = Vector3(0.25f, 0.45f, 0.85f);
        Vector3 sky_horizon = Vector3(0.70f, 0.80f, 0.95f);
        Vector3 ground = Vector3(0.30f, 0.27f, 0.25f);
        float intensity = 5000.0f;
    };

    // What a view draws in place of the lit scene, to look at what the passes before lighting
    // wrote.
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

        // The light that reached each surface, with every surface white.
        Lighting,

        Count
    };

    enum class ViewTarget : u8
    {
        // Draws into the back buffer each frame, at its extent.
        BackBuffer,

        // Draws into a texture of the view's own, at the view's extent, which GetViewTexture
        // returns, as for an editor viewport or a mirror.
        Texture
    };

    // A camera and what it draws into.
    struct ViewParams
    {
        // Where the camera is in the world, which the view matrix is the inverse of.
        Matrix4x4 camera = Matrix4x4::Identity();

        // In radians. The aspect is that of the target.
        float vertical_fov = 1.0f;
        float near_plane = 0.1f;

        ViewTarget target = ViewTarget::BackBuffer;

        // In pixels, for a Texture view. A BackBuffer view takes the extent of the back buffer.
        Vector2i extent;

        u32 layers = AllLayers;

        // The exposure value at ISO 100 the view is seen with: about 15 under a sunny sky, and
        // about 7 in a lit room.
        float exposure = 15.0f;

        bool shadows = true;
        DebugView debug_view = DebugView::None;
    };

    // The matrices of a view as the frame draws it, for passes that project into it and for
    // picking with ConstructRayFromMouse.
    struct ViewMatrices
    {
        Matrix4x4 view;
        Matrix4x4 projection;
        Matrix4x4 view_projection;
        Matrix4x4 inverse_view_projection;
        Vector3 position;
        Vector2i extent;
    };

    // The textures of the render graph a view draws into, which a pass added in a hook reads
    // and writes with the graph keeping the barriers. Each is the extent of the view.
    struct SceneTextures
    {
        // D32_FLOAT, reversed.
        TextureHandle depth;

        // RGBA8_SRGB: the base color, and the occlusion of the material in alpha.
        TextureHandle gbuffer_a;

        // RG16_FLOAT: the normal in the world, octahedral encoded.
        TextureHandle gbuffer_b;

        // RGBA8_UNORM: metallic in red and roughness in green.
        TextureHandle gbuffer_c;

        // RGBA16_FLOAT, in luminance: emissive after the G-buffer pass, and lit after lighting.
        TextureHandle scene_color;

        // What the view is drawn into: the back buffer or the view's texture.
        TextureHandle target;
    };

    // What a hook is given, to add passes to the view the frame is drawing.
    struct PassContext
    {
        RenderGraph* graph = nullptr;
        ViewHandle view;
        const ViewMatrices* matrices = nullptr;
        const SceneTextures* textures = nullptr;
    };
}
