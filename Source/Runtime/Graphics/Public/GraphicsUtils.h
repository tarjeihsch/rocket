#pragma once

#include <optional>
#include <span>
#include <string_view>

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

    // The sprite of the name, or none when the sheet has no such sprite or it lies outside the atlas.
    std::optional<Sprite> FindSprite(const SpriteSheet& sheet, std::string_view name, const Bitmap& atlas);
}

// Whether the sprites are sorted by name, each once, and none is empty.
bool AreSpritesValid(std::span<const SpriteRect> sprites);

bool HasBitmapFlags(BitmapFlags flags, BitmapFlags wanted);
u64 GetBitmapMipSize(const Bitmap& bitmap, u32 mip);
u64 GetBitmapMipOffset(const Bitmap& bitmap, u32 mip);
std::span<const u8> GetBitmapMipTexels(const Bitmap& bitmap, u32 mip);
