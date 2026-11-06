#pragma once

#include <cstddef>
#include <type_traits>
#include <vector>

#include <Color.h>
#include <CoreTypes.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>
#include <Window.h>

#include "GraphicsTypes.h"

inline RHI::GPUPresentMode GetPresentMode(EVSyncMode mode)
{
    switch (mode)
    {
        case EVSyncMode::Off: return RHI::GPUPresentMode::Immediate;
        case EVSyncMode::On: return RHI::GPUPresentMode::FIFO;
        case EVSyncMode::Adaptive: return RHI::GPUPresentMode::FIFOAdaptive;
    }

    return RHI::GPUPresentMode::Immediate;
}

class MeshBuilder
{
public:
    MeshBuilder& AddTriangle(
        const Vertex& a,
        const Vertex& b,
        const Vertex& c);

    MeshBuilder& AddQuad(
        const Vertex& a,
        const Vertex& b,
        const Vertex& c,
        const Vertex& d);

    Mesh Build() const;

    void Clear();

private:
    Mesh mesh;
};

class PrimitiveBuilder
{
public:
    PrimitiveBuilder();

    PrimitiveBuilder& SetColor(Color32 color);
    PrimitiveBuilder& SetExtent(Vector3 extent);

    Mesh BuildTriangle() const;
    Mesh BuildQuad() const;
    Mesh BuildBox() const;

private:
    Color32 color;
    Vector3 extent;
};

ShaderBufferReference MakeBufferReference(const BufferSlice& slice);

// Each frame owns a fixed slice. BeginFrame requires the caller to have retired
// its previous GPU consumers. Flush records copies on the consuming queue,
// outside a render pass, before submitting any work that reads the slice.
class UploadBuffer
{
public:
    ~UploadBuffer();

    void Initialize(u32 frame_capacity, u32 buffer_index, RHI::GPUMemoryPool* upload_pool = nullptr);
    void Reset();
    void BeginFrame(u32 frame);
    BufferSlice Upload(const void* data, u32 size, u32 alignment = 16);
    BufferSlice GetBufferSlice(u32 offset = 0) const;

    bool HasPendingCopies() const;
    void Flush(RHI::GPUCommandList* command_list = nullptr);

private:
    std::unique_ptr<RHI::GPUBuffer> upload_buffer;
    std::unique_ptr<RHI::GPUBuffer> device_buffer;
    u8* mapped = nullptr;
    u32 frame_capacity = 0;
    u32 buffer_index = InvalidResourceIndex;
    u32 frame = InvalidResourceIndex;
    u32 offset = 0;
    bool flushed = true;
    bool device_initialized = false;
};

class UserBufferBuilder
{
public:
    template <typename T>
        requires (!std::is_pointer_v<T>)
    UserBufferBuilder& Add(const T& value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        Append(&value, sizeof(T), alignof(T));
        return *this;
    }

    template <typename T>
    UserBufferBuilder& Add(const T* values, u32 count = 1)
    {
        static_assert(std::is_trivially_copyable_v<T> && !std::is_pointer_v<T>);
        Append(values, sizeof(T) * count, alignof(T));
        return *this;
    }

    UserBufferBuilder& AddBuffer(const BufferSlice& buffer);

    UserBuffer Build(UploadBuffer& upload_buffer);

    void Clear();
    u32 GetEntryCount() const;

private:
    struct Entry
    {
        size_t offset;
        BufferSlice buffer;
    };

    void Append(const void* source, size_t size, size_t alignment);

    std::vector<u8> data;
    std::vector<Entry> entries;
    u32 alignment = 16;
};

template<size_t BufferCount = 8, size_t TextureCount = 8>
struct BarrierBatch
{
    constexpr BarrierBatch& Add(RHI::GPUBuffer* buffer, RHI::GPUAccessType from, RHI::GPUAccessType to)
    {
        ensure(buffer_barrier_count < BufferCount);
        buffer_barrier_data[buffer_barrier_count++] = { buffer, from, to };
        return *this;
    }

    constexpr BarrierBatch& Add(RHI::GPUTexture* texture, RHI::GPUTextureLayout from, RHI::GPUTextureLayout to)
    {
        ensure(texture_barrier_count < TextureCount);
        texture_barrier_data[texture_barrier_count++] = { texture, from, to };
        return *this;
    }

    void Submit(RHI::GPUCommandList* command_list) const
    {
        command_list->Barrier(buffer_barrier_data, buffer_barrier_count, texture_barrier_data, texture_barrier_count);
    }

private:
    RHI::GPUBufferBarrier buffer_barrier_data[BufferCount > 0 ? BufferCount : 1] = {};
    RHI::GPUTextureBarrier texture_barrier_data[TextureCount > 0 ? TextureCount : 1] = {};

    uint16_t buffer_barrier_count = 0;
    uint16_t texture_barrier_count = 0;
};

AABB ComputeSurfaceAABB(const Mesh& surface);
float ComputeSurfaceArea(const Mesh& surface);
float ComputeSurfaceVolume(const Mesh& surface);

bool ContainsAABB(const AABB& self, const AABB& other);
bool IntersectsAABB(const AABB& self, const AABB& other);

// Constructs a pyramidal view frustum (left, right, top, bottom, near, far planes)
// from a combined view/projection matrix. Plane normals point towards the
// interior of the frustum.
Frustum ComputeFrustum(const Matrix4x4& view_matrix, const Matrix4x4& projection_matrix);

// Moves frustum planes along their (unit) normals. inset > 0 shrinks (stricter
// cull); inset < 0 expands. Affects left, right, top, and bottom only.
void ShrinkFrustum(Frustum& frustum, float inset);

// Tests whether an AABB intersects with (or is fully contained by) a frustum.
// Uses the positive-vertex (p-vertex) method against each frustum plane.
bool IntersectsFrustumAABB(const Frustum& frustum, const AABB& aabb);

// Transforms an AABB by a matrix, producing a new axis-aligned bounding box
// that encloses the original box after transformation (e.g. local to world space).
AABB TransformAABB(const Matrix4x4& matrix, const AABB& aabb);



void IntersectRayAABB(const Ray& ray, const AABB& aabb, RayHit& result);
void IntersectRayTriangle(const Ray& ray, const Vector3& v0, const Vector3& v1, const Vector3& v2, RayHit& result);
void IntersectRaySurface(const Ray& ray, const Mesh& surface, RayHit& result);

Ray ConstructRayFromDirection(const Vector3& origin, const Vector3& direction);
Ray ConstructRayFromLine(const Vector3& start, const Vector3& end);
Ray ConstructRayFromMouse(const Vector2& mouse_position, const Vector2& screen_extent, const Matrix4x4& view_matrix, const Matrix4x4& projection_matrix);
