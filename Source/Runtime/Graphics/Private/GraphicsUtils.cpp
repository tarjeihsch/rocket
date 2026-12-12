#include "GraphicsUtils.h"

#include <algorithm>
#include <cstddef>

#include <Math/MathUtils.h>

static_assert(sizeof(ShaderTextureReference) == 8);
static_assert(sizeof(Vertex) == 60 && sizeof(Color32) == 4);
static_assert(offsetof(Vertex, normal) == 12 && offsetof(Vertex, color) == 24 && offsetof(Vertex, uv0) == 28 && offsetof(Vertex, uv1) == 36 && offsetof(Vertex, tangent) == 44);

Archive& operator<<(Archive& archive, Bitmap& bitmap)
{
    archive << bitmap.width << bitmap.height << bitmap.format << bitmap.mip_count << bitmap.flags << bitmap.texels.offset << bitmap.texels.size;
    return archive;
}

u64 Bitmap::GetMemorySize(const Bitmap& bitmap)
{
    return sizeof(Bitmap) + bitmap.texels.size + bitmap.cpu_texels.size();
}

Archive& operator<<(Archive& archive, Shader& shader)
{
    archive << shader.stage << shader.format << shader.bytecode;
    return archive;
}

u64 Shader::GetMemorySize(const Shader& shader)
{
    return sizeof(Shader) + shader.bytecode.size();
}

Archive& operator<<(Archive& archive, Mesh& mesh)
{
    archive << mesh.aabb.min << mesh.aabb.max << mesh.vertex_count << mesh.index_count << mesh.geometry.offset << mesh.geometry.size << mesh.submeshes << mesh.material_slots;
    return archive;
}

u64 Mesh::GetMemorySize(const Mesh& mesh)
{
    return sizeof(Mesh) + mesh.geometry.size;
}

bool HasBitmapFlags(BitmapFlags flags, BitmapFlags wanted)
{
    return (static_cast<u32>(flags) & static_cast<u32>(wanted)) == static_cast<u32>(wanted);
}

u64 GetBitmapMipSize(const Bitmap& bitmap, u32 mip)
{
    const u64 width = (std::max)(bitmap.width >> mip, 1u);
    const u64 height = (std::max)(bitmap.height >> mip, 1u);
    return bitmap.format == BitmapFormat::RGBA8 ? width * height * 4 : ((width + 3) / 4) * ((height + 3) / 4) * 16;
}

u64 GetBitmapMipOffset(const Bitmap& bitmap, u32 mip)
{
    u64 offset = 0;
    for (u32 larger = 0; larger < mip; ++larger)
    {
        offset += GetBitmapMipSize(bitmap, larger);
    }
    return offset;
}

namespace Graphics
{
    RHI::GPUFormat GetBitmapFormat(BitmapFormat format)
    {
        switch (format)
        {
            case BitmapFormat::RGBA8: return RHI::GPUFormat::RGBA8_UNORM;
            case BitmapFormat::BC5:   return RHI::GPUFormat::BC5_UNORM;
            case BitmapFormat::BC7:   return RHI::GPUFormat::BC7_UNORM;
        }
        return RHI::GPUFormat::Unknown;
    }

    ImageDesc MakeImageDesc(const Bitmap& bitmap, const char* name)
    {
        ImageDesc desc;
        desc.width = bitmap.width;
        desc.height = bitmap.height;
        desc.mips = (std::max)(1u, bitmap.mip_count);
        desc.format = GetBitmapFormat(bitmap.format);
        desc.usage = ImageUsage::Sampled;
        desc.name = name;
        return desc;
    }
}

std::span<const u8> GetBitmapMipTexels(const Bitmap& bitmap, u32 mip)
{
    if (mip >= bitmap.mip_count || bitmap.cpu_texels.empty())
    {
        return {};
    }

    const u64 offset = GetBitmapMipOffset(bitmap, mip);
    const u64 size = GetBitmapMipSize(bitmap, mip);
    return offset + size <= bitmap.cpu_texels.size()
        ? std::span<const u8>(bitmap.cpu_texels).subspan(offset, size)
        : std::span<const u8>();
}

static AABB ComputeAABB(const std::vector<Vertex>& vertices)
{
    if (vertices.empty())
    {
        return {};
    }

    AABB result = { vertices[0].position, vertices[0].position };
    for (const Vertex& vertex : vertices)
    {
        result.min = Vector3(Math::Min(result.min.x, vertex.position.x), Math::Min(result.min.y, vertex.position.y), Math::Min(result.min.z, vertex.position.z));
        result.max = Vector3(Math::Max(result.max.x, vertex.position.x), Math::Max(result.max.y, vertex.position.y), Math::Max(result.max.z, vertex.position.z));
    }
    return result;
}

MeshBuilder& MeshBuilder::AddTriangle(const Vertex& a, const Vertex& b, const Vertex& c)
{
    const u32 base = static_cast<u32>(mesh.vertices.size());
    mesh.vertices.push_back(a);
    mesh.vertices.push_back(b);
    mesh.vertices.push_back(c);
    mesh.faces.push_back(Face{ { base, base + 1, base + 2 } });
    return *this;
}

MeshBuilder& MeshBuilder::AddQuad(const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d)
{
    const u32 base = static_cast<u32>(mesh.vertices.size());
    mesh.vertices.push_back(a);
    mesh.vertices.push_back(b);
    mesh.vertices.push_back(c);
    mesh.vertices.push_back(d);
    mesh.faces.push_back(Face{ { base, base + 1, base + 2 } });
    mesh.faces.push_back(Face{ { base, base + 2, base + 3 } });
    return *this;
}

Mesh MeshBuilder::Build() const
{
    Mesh result = mesh;
    result.aabb = ComputeAABB(result.vertices);
    result.submeshes = { Submesh{ 0, static_cast<u32>(result.faces.size() * 3), result.aabb, 0 } };
    result.material_slots = { MaterialSlot{ 0, 0 } };
    return result;
}

void MeshBuilder::Clear()
{
    mesh = {};
}

static void AddFace(MeshBuilder& builder, const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d, const Vector3& normal, Color32 color)
{
    const Vector3 tangent = (b - a).Normalize();
    const float sign = normal.Cross(tangent).Dot(d - a) < 0.0f ? -1.0f : 1.0f;
    const Vector4 tangent_sign(tangent.x, tangent.y, tangent.z, sign);

    builder.AddQuad(
        { a, normal, color, Vector2(0.0f, 0.0f), Vector2(0.0f, 0.0f), tangent_sign },
        { b, normal, color, Vector2(1.0f, 0.0f), Vector2(1.0f, 0.0f), tangent_sign },
        { c, normal, color, Vector2(1.0f, 1.0f), Vector2(1.0f, 1.0f), tangent_sign },
        { d, normal, color, Vector2(0.0f, 1.0f), Vector2(0.0f, 1.0f), tangent_sign });
}

PrimitiveBuilder& PrimitiveBuilder::SetColor(Color32 primitive_color)
{
    color = primitive_color;
    return *this;
}

PrimitiveBuilder& PrimitiveBuilder::SetExtent(Vector3 primitive_extent)
{
    extent = primitive_extent;
    return *this;
}

Mesh PrimitiveBuilder::BuildTriangle() const
{
    const float half_x = extent.x * 0.5f;
    const float half_y = extent.y * 0.5f;
    const Vector3 normal(0.0f, 0.0f, 1.0f);
    const Vector4 tangent(1.0f, 0.0f, 0.0f, 1.0f);

    return MeshBuilder()
        .AddTriangle(
            { Vector3(-half_x, -half_y, 0.0f), normal, color, Vector2(0.0f, 0.0f), Vector2(0.0f, 0.0f), tangent },
            { Vector3( half_x, -half_y, 0.0f), normal, color, Vector2(1.0f, 0.0f), Vector2(1.0f, 0.0f), tangent },
            { Vector3( 0.0f,   half_y, 0.0f), normal, color, Vector2(0.5f, 1.0f), Vector2(0.5f, 1.0f), tangent })
        .Build();
}

Mesh PrimitiveBuilder::BuildQuad() const
{
    const float half_x = extent.x * 0.5f;
    const float half_y = extent.y * 0.5f;

    MeshBuilder builder;
    AddFace(builder,
        Vector3(-half_x, -half_y, 0.0f),
        Vector3( half_x, -half_y, 0.0f),
        Vector3( half_x,  half_y, 0.0f),
        Vector3(-half_x,  half_y, 0.0f),
        Vector3(0.0f, 0.0f, 1.0f),
        color);
    return builder.Build();
}

Mesh PrimitiveBuilder::BuildBox() const
{
    const float half_x = extent.x * 0.5f;
    const float half_y = extent.y * 0.5f;
    const float half_z = extent.z * 0.5f;

    const Vector3 c000(-half_x, -half_y, -half_z);
    const Vector3 c100( half_x, -half_y, -half_z);
    const Vector3 c110( half_x,  half_y, -half_z);
    const Vector3 c010(-half_x,  half_y, -half_z);
    const Vector3 c001(-half_x, -half_y,  half_z);
    const Vector3 c101( half_x, -half_y,  half_z);
    const Vector3 c111( half_x,  half_y,  half_z);
    const Vector3 c011(-half_x,  half_y,  half_z);

    MeshBuilder builder;
    AddFace(builder, c001, c101, c111, c011, Vector3( 0.0f,  0.0f,  1.0f), color);
    AddFace(builder, c000, c010, c110, c100, Vector3( 0.0f,  0.0f, -1.0f), color);
    AddFace(builder, c100, c110, c111, c101, Vector3( 1.0f,  0.0f,  0.0f), color);
    AddFace(builder, c000, c001, c011, c010, Vector3(-1.0f,  0.0f,  0.0f), color);
    AddFace(builder, c010, c011, c111, c110, Vector3( 0.0f,  1.0f,  0.0f), color);
    AddFace(builder, c000, c100, c101, c001, Vector3( 0.0f, -1.0f,  0.0f), color);
    return builder.Build();
}
