#pragma once

#include <cstdint>

#include <Delegate.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>

#include "RenderingMacros.h"
#include "RenderingTypes.h"

namespace Rendering
{
    InstanceHandle CreateInstance(u64 model, const Matrix4x4& transform, const InstanceParams& params = {});
    void DestroyInstance(InstanceHandle instance);
    bool IsValid(InstanceHandle instance);

    void SetTransform(InstanceHandle instance, const Matrix4x4& transform);
    void SetModel(InstanceHandle instance, u64 model);
    void SetMaterial(InstanceHandle instance, u32 slot, u64 material);
    void SetVisible(InstanceHandle instance, bool visible);
    void SetCastShadows(InstanceHandle instance, bool cast_shadows);
    void SetLayers(InstanceHandle instance, u32 layers);

    LightHandle CreateLight(const LightParams& params);
    void DestroyLight(LightHandle light);
    bool IsValid(LightHandle light);
    LightParams GetLight(LightHandle light);
    void SetLight(LightHandle light, const LightParams& params);
    void SetLightTransform(LightHandle light, const Vector3& position, const Vector3& direction);

    ViewHandle CreateView(const ViewParams& params);
    void DestroyView(ViewHandle view);
    bool IsValid(ViewHandle view);
    ViewParams GetView(ViewHandle view);
    void SetView(ViewHandle view, const ViewParams& params);
    void SetCamera(ViewHandle view, const Matrix4x4& camera);
    ViewMatrices GetViewMatrices(ViewHandle view);
    const Texture2D* GetViewTexture(ViewHandle view);

    void SetEnvironment(const EnvironmentParams& params);

    SceneTextures RecordView(RenderGraph& graph, ViewHandle view, TextureHandle target);

    extern MulticastDelegate<void(const PassContext&)> OnAfterGBuffer;
    extern MulticastDelegate<void(const PassContext&)> OnAfterLighting;
    extern MulticastDelegate<void(const PassContext&)> OnBeforeTonemap;
    extern MulticastDelegate<void(const PassContext&)> OnAfterTonemap;
}

// Rotations are four floats as w, x, y, z.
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
    RENDERING_API void Rendering_SetDebugView(uint32_t view, uint32_t debug_view);
}
