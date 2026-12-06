#pragma once

#include <span>
#include <vector>

#include <CoreTypes.h>
#include <GraphicsTypes.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>

#include "RenderingTypes.h"

namespace Rendering
{
    GPUInstance MakeGPUInstance(const Matrix4x4& transform, const InstanceParams& params);
    void BuildDrawRecords(const Model& model, u32 instance, std::span<const u32> slot_materials, std::vector<GPUDrawRecord>& records);
    bool ResolveMaterial(const Material& material, const TextureLookup& find_texture, GPUMaterial& resolved);
    FrustumPlanes ComputeFrustumPlanes(const Matrix4x4& view_projection);
    bool IntersectsFrustum(const FrustumPlanes& planes, const Vector3f& center, const Vector3f& extent);
    Vector2f EncodeOctahedral(const Vector3f& normal);
    Vector3f DecodeOctahedral(const Vector2f& encoded);
    ViewMatrices ComputeViewMatrices(const ViewParams& params, Vector2i extent);
    float ComputeExposure(float ev100);
    GPULight MakeGPULight(const LightParams& params);
}
