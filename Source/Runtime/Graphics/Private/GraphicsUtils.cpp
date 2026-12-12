#include "GraphicsUtils.h"

#include <algorithm>
#include <cstddef>

#include <Math/MathUtils.h>

static_assert(sizeof(ShaderTextureReference) == 8);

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
