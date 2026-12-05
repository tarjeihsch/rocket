#pragma once

#include <cstdint>

#include <Delegate.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>

#include "RenderingTypes.h"

// Draws the scene it holds, a set of instances of models and lights, with a deferred renderer:
// a G-buffer pass of every visible instance, lighting in a compute pass, the sky, and a tone
// map into what each view draws into. It draws every view in each frame Graphics records, the
// views that draw into textures first.
//
// The scene is retained: an instance or light is created once and changed when it changes, and
// the renderer keeps what it needs on the GPU. An instance of a model or a material that is not
// resident yet draws once it is.
namespace Rendering
{
    // An instance of the model loaded under the asset ID, at the transform. The model's
    // submeshes draw with the materials of its slots until SetMaterial overrides them. Returns
    // an invalid handle when every slot is taken.
    InstanceHandle CreateInstance(u64 model, const Matrix4x4& transform, const InstanceParams& params = {});
    void DestroyInstance(InstanceHandle instance);
    bool IsValid(InstanceHandle instance);

    // The transform of the frame before is kept, for the motion of the instance.
    void SetTransform(InstanceHandle instance, const Matrix4x4& transform);
    void SetModel(InstanceHandle instance, u64 model);

    // Draws the submeshes of the slot with the material loaded under the asset ID, or with
    // the slot's own for 0. A slot the model does not have is ignored.
    void SetMaterial(InstanceHandle instance, u32 slot, u64 material);

    void SetVisible(InstanceHandle instance, bool visible);
    void SetCastShadows(InstanceHandle instance, bool cast_shadows);
    void SetLayers(InstanceHandle instance, u32 layers);

    // Returns an invalid handle when every slot is taken.
    LightHandle CreateLight(const LightParams& params);
    void DestroyLight(LightHandle light);
    bool IsValid(LightHandle light);

    LightParams GetLight(LightHandle light);
    void SetLight(LightHandle light, const LightParams& params);

    // Moves the light, without the rest of its parameters.
    void SetLightTransform(LightHandle light, const Vector3& position, const Vector3& direction);

    void SetEnvironment(const EnvironmentParams& params);

    // A view draws in each frame from the one after it is created. Returns an invalid handle
    // when every slot is taken.
    ViewHandle CreateView(const ViewParams& params);
    void DestroyView(ViewHandle view);
    bool IsValid(ViewHandle view);

    ViewParams GetView(ViewHandle view);
    void SetView(ViewHandle view, const ViewParams& params);

    // Moves the camera of the view, without the rest of its parameters.
    void SetCamera(ViewHandle view, const Matrix4x4& camera);

    // The matrices the view was last drawn with.
    ViewMatrices GetViewMatrices(ViewHandle view);

    // The texture a Texture view draws into, which lives as long as the view and is made again
    // as its extent changes, or nullptr for a BackBuffer view. A texture in the bindless array,
    // so the UI and materials can sample it.
    const Texture2D* GetViewTexture(ViewHandle view);

    // Adds the passes that draw the view into the target to the graph, and returns the
    // textures they drew into. The renderer calls it for each view in each frame. A host that
    // records its own frames, as a test does, calls it between BeginFrame and EndFrame.
    SceneTextures RecordView(RenderGraph& graph, ViewHandle view, TextureHandle target);

    // Broadcast as each view is recorded, for passes of a game's own: after the G-buffer pass,
    // when the scene textures hold the surfaces; after lighting, when the scene color is lit;
    // before the tone map, which is where transparent surfaces draw; and after it, when the
    // target holds the view as it is shown.
    extern MulticastDelegate<void(const PassContext&)> OnAfterGBuffer;
    extern MulticastDelegate<void(const PassContext&)> OnAfterLighting;
    extern MulticastDelegate<void(const PassContext&)> OnBeforeTonemap;
    extern MulticastDelegate<void(const PassContext&)> OnAfterTonemap;
}

// The C bridge of the rendering module, the functions of the namespace that the scripts call
// through ffi.C. They are defined in Rendering.cpp. A handle is its id, 0 for none, a position
// three floats, a rotation four floats as w, x, y, z, and a scale three floats.
extern "C"
{
    RENDERING_API uint32_t Rendering_CreateInstance(uint64_t model, const float* position, const float* rotation, const float* scale);
    RENDERING_API void Rendering_DestroyInstance(uint32_t instance);
    RENDERING_API void Rendering_SetTransform(uint32_t instance, const float* position, const float* rotation, const float* scale);
    RENDERING_API void Rendering_SetMaterial(uint32_t instance, uint32_t slot, uint64_t material);
    RENDERING_API void Rendering_SetVisible(uint32_t instance, bool visible);

    RENDERING_API uint32_t Rendering_CreateLight(const Rendering::LightParams* params);
    RENDERING_API void Rendering_DestroyLight(uint32_t light);
    RENDERING_API void Rendering_SetLight(uint32_t light, const Rendering::LightParams* params);
    RENDERING_API void Rendering_GetDefaultLightParams(Rendering::LightParams* params);

    RENDERING_API void Rendering_SetEnvironment(const Rendering::EnvironmentParams* params);

    // The debug view of the view, as DebugView numbers it. One that is not of the enum is ignored.
    RENDERING_API void Rendering_SetDebugView(uint32_t view, uint32_t debug_view);
}
