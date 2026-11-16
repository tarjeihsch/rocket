#include "ECSUtils.h"

#include <algorithm>
#include <vector>

#include <Archive.h>

bool ECS::WriteImage(Archive& archive, u32 max_actors, u32 actor_count, std::span<const ImageComponent> components)
{
    if (actor_count > max_actors)
    {
        return false;
    }

    std::vector<const ImageComponent*> sorted;

    for (const ImageComponent& component : components)
    {
        if (component.data.size() != component.actors.size() * component.stride)
        {
            return false;
        }

        if (std::ranges::any_of(component.actors, [actor_count](ActorID actor) { return actor >= actor_count; }))
        {
            return false;
        }

        sorted.push_back(&component);
    }

    std::ranges::sort(sorted, {}, &ImageComponent::hash);

    u32 magic = ImageMagic;
    u32 version = ImageVersion;
    u32 component_count = static_cast<u32>(components.size());
    archive << magic << version << component_count;

    std::vector<u64> live((max_actors + 63) / 64);

    for (u32 actor = 0; actor < actor_count; ++actor)
    {
        live[actor / 64] |= 1ull << (actor % 64);
    }

    archive.Serialize(live.data(), live.size() * sizeof(u64));

    for (const ImageComponent* component : sorted)
    {
        u64 hash = component->hash;
        u32 count = static_cast<u32>(component->actors.size());
        archive << hash << count;

        archive.Serialize(const_cast<ActorID*>(component->actors.data()), count * sizeof(ActorID));
        archive.Serialize(const_cast<std::byte*>(component->data.data()), component->data.size());
    }

    return true;
}
