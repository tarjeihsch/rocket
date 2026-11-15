#pragma once

#include <cstddef>
#include <span>

#include <Archive.h>
#include <CoreTypes.h>
#include <ECSTypes.h>

namespace ECS
{
    // 'WRLD' read as a little-endian u32: the header of the ECS in a level image.
    inline constexpr u32 ImageMagic = 0x444C5257u;
    inline constexpr u32 ImageVersion = 2;

    struct ImageComponent
    {
        u64 hash = 0;
        u32 stride = 0;
        std::span<const ActorID> actors;
        std::span<const std::byte> data;
    };

    bool WriteImage(Archive& archive, u32 max_actors, u32 actor_count, std::span<const ImageComponent> components);
}
