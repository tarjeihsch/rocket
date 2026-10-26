#pragma once

#include <cstddef>
#include <vector>

#include <Color.h>
#include <CoreTypes.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>

#include "GraphicsTypes.h"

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

class UserBufferBuilder
{
public:
    template <typename T>
    UserBufferBuilder& Add(const T& value)
    {
        Append(&value, sizeof(T), alignof(T));
        return *this;
    }

    template <typename T>
    UserBufferBuilder& Add(const T* values, u32 count = 1)
    {
        Append(values, sizeof(T) * count, alignof(T));
        return *this;
    }

    UserBufferBuilder& AddAddress(u64 address);

    UserBuffer Build();

    void Clear();
    u32 GetEntryCount() const;

private:
    struct Entry
    {
        size_t offset;
        u64 address;
        bool is_external_address;
    };

    void Append(const void* source, size_t size, size_t alignment);

    std::vector<u8> data;
    std::vector<Entry> entries;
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