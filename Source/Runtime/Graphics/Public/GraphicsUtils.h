#pragma once

#include <span>

#include "GraphicsTypes.h"

inline constexpr u32 AllBitmapFlags = static_cast<u32>(BitmapFlags::CpuReadable);

namespace Graphics
{
    constexpr u32 GetGroupCount(u32 count, u32 group_size)
    {
        return (count + group_size - 1) / group_size;
    }

    constexpr ResourceAccess operator|(ResourceAccess a, ResourceAccess b)
    {
        return static_cast<ResourceAccess>(static_cast<u16>(a) | static_cast<u16>(b));
    }

    constexpr bool HasAccess(ResourceAccess access, ResourceAccess wanted)
    {
        return (static_cast<u16>(access) & static_cast<u16>(wanted)) != 0;
    }

    constexpr bool HasUsage(ImageUsage usage, ImageUsage wanted)
    {
        return (static_cast<u8>(usage) & static_cast<u8>(wanted)) != 0;
    }

    RHI::GPUFormat GetBitmapFormat(BitmapFormat format);
    ImageDesc MakeImageDesc(const Bitmap& bitmap, const char* name = nullptr);
}

bool HasBitmapFlags(BitmapFlags flags, BitmapFlags wanted);
u64 GetBitmapMipSize(const Bitmap& bitmap, u32 mip);
u64 GetBitmapMipOffset(const Bitmap& bitmap, u32 mip);
std::span<const u8> GetBitmapMipTexels(const Bitmap& bitmap, u32 mip);

class MeshBuilder
{
public:
    MeshBuilder& AddTriangle(const Vertex& a, const Vertex& b, const Vertex& c);
    MeshBuilder& AddQuad(const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d);

    Mesh Build() const;
    void Clear();

private:
    Mesh mesh;
};

class PrimitiveBuilder
{
public:
    PrimitiveBuilder& SetColor(Color32 primitive_color);
    PrimitiveBuilder& SetExtent(Vector3 primitive_extent);

    Mesh BuildTriangle() const;
    Mesh BuildQuad() const;
    Mesh BuildBox() const;

private:
    Vector3 extent = Vector3(1.0f, 1.0f, 1.0f);
    Color32 color;
};
