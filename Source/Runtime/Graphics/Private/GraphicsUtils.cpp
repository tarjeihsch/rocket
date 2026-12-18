#include "GraphicsUtils.h"

#include <algorithm>
#include <cstddef>
#include <functional>

#include <Math/MathUtils.h>

static_assert(sizeof(ShaderTextureReference) == 8);

u64 Bitmap::GetMemorySize(const Bitmap& bitmap)
{
    return sizeof(Bitmap) + bitmap.texels.size + bitmap.cpu_texels.size();
}

u64 SpriteSheet::GetMemorySize(const SpriteSheet& sheet)
{
    u64 size = sizeof(SpriteSheet) + sheet.sprites.capacity() * sizeof(SpriteRect);

    for (const SpriteRect& sprite : sheet.sprites)
    {
        size += sprite.name.capacity();
    }

    return size;
}

bool AreSpritesValid(std::span<const SpriteRect> sprites)
{
    for (size_t index = 0; index < sprites.size(); ++index)
    {
        if (sprites[index].width == 0 || sprites[index].height == 0 || (index > 0 && sprites[index - 1].name >= sprites[index].name))
        {
            return false;
        }
    }

    return true;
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
    const u64 width = Math::Max(bitmap.width >> mip, 1u);
    const u64 height = Math::Max(bitmap.height >> mip, 1u);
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
        desc.mips = Math::Max(1u, bitmap.mip_count);
        desc.format = GetBitmapFormat(bitmap.format);
        desc.usage = ImageUsage::Sampled;
        desc.name = name;
        return desc;
    }
    std::optional<Sprite> FindSprite(const SpriteSheet& sheet, std::string_view name, const Bitmap& atlas)
    {
        const auto found = std::ranges::lower_bound(sheet.sprites, name, std::less<>(), &SpriteRect::name);

        if (found == sheet.sprites.end() || found->name != name || atlas.width == 0 || atlas.height == 0)
        {
            return std::nullopt;
        }

        const u64 right = static_cast<u64>(found->x) + found->width;
        const u64 bottom = static_cast<u64>(found->y) + found->height;

        if (right > atlas.width || bottom > atlas.height)
        {
            return std::nullopt;
        }

        const float width = static_cast<float>(atlas.width);
        const float height = static_cast<float>(atlas.height);

        Sprite sprite;
        sprite.atlas = sheet.atlas;
        sprite.uv_rect = Vector4(found->x / width, found->y / height, found->width / width, found->height / height);
        sprite.size = Vector2(static_cast<float>(found->width), static_cast<float>(found->height));
        return sprite;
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
