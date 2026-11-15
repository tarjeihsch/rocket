#include "ECSSchema.h"

#include <algorithm>

#include <Utils/File.h>

#include "ECSGlobals.h"

Schema ECS::BuildSchema()
{
    Schema schema;
    schema.max_actors = MAX_ACTORS;

    for (u32 index = 0; index < g_ecs_component_count; ++index)
    {
        const ComponentStorage& storage = *g_ecs_components[index];

        if (storage.name.empty())
        {
            continue;
        }

        ComponentSchema& component = schema.components.emplace_back();
        component.name = storage.name;
        component.hash = storage.hash;
        component.stride = storage.stride;
        component.capacity = storage.capacity;
        component.initial.assign(reinterpret_cast<const u8*>(storage.initial), reinterpret_cast<const u8*>(storage.initial) + storage.stride);

        for (const ECSField& field : storage.fields)
        {
            FieldSchema& described = component.fields.emplace_back();
            described.name = field.name;
            described.type = field.type;
            described.offset = static_cast<u32>(field.offset);
            described.enumerators.assign(field.enumerators.begin(), field.enumerators.end());
        }
    }

    std::ranges::sort(schema.components, {}, &ComponentSchema::name);

    return schema;
}

bool ECS::SaveSchema(const std::filesystem::path& path)
{
    Schema schema = BuildSchema();

    std::vector<u8> data;
    MemoryWriter writer(data);
    writer << schema;

    return SaveFileAtomic(path, data) != SaveResult::Failed;
}
