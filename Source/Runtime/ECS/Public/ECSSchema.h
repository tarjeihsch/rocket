#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include <Archive.h>
#include <CoreTypes.h>

struct FieldSchema
{
    std::string name;
    std::string type;
    u32 offset = 0;
    std::vector<std::string> enumerators;

    friend Archive& operator<<(Archive& archive, FieldSchema& field)
    {
        archive << field.name << field.type << field.offset << field.enumerators;
        return archive;
    }
};

struct ComponentSchema
{
    std::string name;
    u64 hash = 0;
    u32 stride = 0;
    u32 capacity = 0;
    std::vector<u8> initial;
    std::vector<FieldSchema> fields;

    friend Archive& operator<<(Archive& archive, ComponentSchema& component)
    {
        archive << component.name << component.hash << component.stride << component.capacity << component.initial << component.fields;
        return archive;
    }
};

struct Schema
{
    static constexpr u32 Magic = 0x4D484353u;
    static constexpr u32 Version = 1;

    u32 max_actors = 0;
    std::vector<ComponentSchema> components;

    friend Archive& operator<<(Archive& archive, Schema& schema)
    {
        u32 magic = Magic;
        u32 version = Version;
        archive << magic << version;

        if (magic != Magic || version != Version)
        {
            archive.SetError();
            return archive;
        }

        archive << schema.max_actors << schema.components;
        return archive;
    }
};

namespace ECS
{
    Schema BuildSchema();
    bool SaveSchema(const std::filesystem::path& path);
}
