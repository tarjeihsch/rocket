#pragma once

#include <span>

#include <Archive.h>
#include <CoreTypes.h>
#include <ECSTypes.h>

namespace ECS
{
    // Writes the level image ECS::Serialize writes for a world whose first actor_count
    // actors are live and whose components hold the given actors and bytes.
    bool WriteImage(ArchiveWriter& archive, u32 max_actors, u32 actor_count, std::span<const ImageComponent> components);
}
