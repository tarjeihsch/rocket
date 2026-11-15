#include "CookBridge.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <CookProtocol.h>
#include <ECSImage.h>
#include <ECSSchema.h>
#include <ECSTypes.h>
#include <GraphicsTypes.h>
#include <Utils/DirectoryWatcher.h>
#include <VMTypes.h>

#include "Cook.h"
#include "CookKernels.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

static_assert(sizeof(Vertex) == 60);
static_assert(offsetof(Vertex, position) == 0);
static_assert(offsetof(Vertex, normal) == 12);
static_assert(offsetof(Vertex, color) == 24);
static_assert(offsetof(Vertex, uv0) == 28);
static_assert(offsetof(Vertex, uv1) == 36);
static_assert(offsetof(Vertex, tangent) == 44);

struct AssetVersionEntry
{
    std::string_view name;
    u32 version;
};

static constexpr AssetVersionEntry AssetVersions[] =
{
    { Mesh::AssetName, Mesh::AssetVersion },
    { Bitmap::AssetName, Bitmap::AssetVersion },
    { Material::AssetName, Material::AssetVersion },
    { Font::AssetName, Font::AssetVersion },
    { Level::AssetName, Level::AssetVersion },
    { Script::AssetName, Script::AssetVersion },
    { Shader::AssetName, Shader::AssetVersion }
};

static_assert(static_cast<u32>(Log::Level::Info) == 0 && static_cast<u32>(Log::Level::Warning) == 1 && static_cast<u32>(Log::Level::Error) == 2);

static thread_local std::string s_last_error;

#if defined(_WIN32)
static HANDLE s_channel = nullptr;
#endif

static u32 Fail(std::string message)
{
    s_last_error = std::move(message);
    return 0;
}

static u32 Finish(SaveResult result, const char* path)
{
    if (result == SaveResult::Failed)
    {
        return Fail(std::format("failed to write {}", path));
    }

    s_last_error.clear();

    return static_cast<u32>(result);
}

static std::filesystem::path ToPath(const char* path)
{
    return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(path)));
}

static Cook::AssetLinks ToLinks(const CookLinks* links)
{
    if (links == nullptr)
    {
        return {};
    }

    return { { links->dependencies, links->dependency_count }, { links->streamed_dependencies, links->streamed_dependency_count } };
}

static std::optional<std::vector<u8>> ReadFile(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);

    if (!file)
    {
        return std::nullopt;
    }

    std::vector<u8> data(static_cast<size_t>(file.tellg()));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));

    if (!file)
    {
        return std::nullopt;
    }

    return data;
}

static void Send(CookEvent& event)
{
#if defined(_WIN32)
    if (s_channel == nullptr)
    {
        return;
    }

    std::vector<u8> frame;
    AppendCookEvent(frame, event);

    DWORD written = 0;
    WriteFile(s_channel, frame.data(), static_cast<DWORD>(frame.size()), &written, nullptr);
#endif
}

struct Watch
{
    explicit Watch(const std::filesystem::path& directory)
        : watcher(directory)
    {
    }

    DirectoryWatcher watcher;
    std::string lines;
};

static Schema& ToSchema(void* schema)
{
    return *static_cast<Schema*>(schema);
}

static void SetMap(MaterialMap& target, const CookMaterialMap& source)
{
    target.bitmap = source.bitmap;
    target.uv_scale = source.uv_scale;
    target.uv_set = source.uv_set;
    target.color_space = static_cast<ColorSpace>(source.color_space);
}

static AABB EmptyBounds()
{
    AABB aabb;
    aabb.min = Vector3((std::numeric_limits<float>::max)());
    aabb.max = Vector3(std::numeric_limits<float>::lowest());

    return aabb;
}

static void Grow(AABB& aabb, const float* position)
{
    for (u32 axis = 0; axis < 3; ++axis)
    {
        aabb.min.data[axis] = (std::min)(aabb.min.data[axis], position[axis]);
        aabb.max.data[axis] = (std::max)(aabb.max.data[axis], position[axis]);
    }
}

extern "C"
{
    COOK_API const char* Cook_GetLastError(void)
    {
        return s_last_error.c_str();
    }

    COOK_API uint64_t Cook_HashName(const char* name)
    {
        return HashName(name);
    }

    COOK_API uint32_t Cook_GetAssetVersion(const char* type_name)
    {
        for (const AssetVersionEntry& entry : AssetVersions)
        {
            if (entry.name == type_name)
            {
                return entry.version;
            }
        }

        return 0;
    }

    COOK_API void Cook_GetFontGlyphRange(uint32_t* first, uint32_t* count)
    {
        *first = FontFirstGlyph;
        *count = FontGlyphCount;
    }

    COOK_API uint32_t Cook_WriteBitmap(const char* path, const CookBitmap* bitmap, const CookLinks* links)
    {
        if (bitmap->format > static_cast<u32>(BitmapFormat::BC7))
        {
            return Fail(std::format("bitmap format {} is not a BitmapFormat", bitmap->format));
        }

        if (bitmap->texel_size == 0 || bitmap->texels == nullptr)
        {
            return Fail("bitmap has no texels");
        }

        Bitmap asset;
        std::memset(&asset, 0, sizeof(asset));
        asset.width = bitmap->width;
        asset.height = bitmap->height;
        asset.format = static_cast<BitmapFormat>(bitmap->format);
        asset.mip_count = bitmap->mip_count;
        asset.texels = { 0, bitmap->texel_size };

        return Finish(Cook::SaveAsset(ToPath(path), asset, ToLinks(links), { bitmap->texels, bitmap->texel_size }), path);
    }

    COOK_API uint32_t Cook_WriteMaterial(const char* path, const CookMaterial* material, const CookLinks* links)
    {
        const CookMaterialMap* maps[] = { &material->base_color_map, &material->metallic_roughness_map, &material->normal_map, &material->occlusion_map, &material->emissive_map };

        for (const CookMaterialMap* map : maps)
        {
            if (map->uv_set >= 2)
            {
                return Fail(std::format("material map uv_set {} is not 0 or 1", map->uv_set));
            }

            if (map->color_space > static_cast<u8>(ColorSpace::SRGB))
            {
                return Fail(std::format("material map color_space {} is not a ColorSpace", map->color_space));
            }
        }

        Material asset;
        std::memset(&asset, 0, sizeof(asset));
        asset.parameters.base_color = Vector4(material->base_color[0], material->base_color[1], material->base_color[2], material->base_color[3]);
        asset.parameters.emissive = Vector3(material->emissive[0], material->emissive[1], material->emissive[2]);
        asset.parameters.metallic = material->metallic;
        asset.parameters.roughness = material->roughness;
        asset.parameters.normal_scale = material->normal_scale;
        asset.parameters.occlusion_strength = material->occlusion_strength;
        SetMap(asset.base_color_map, material->base_color_map);
        SetMap(asset.metallic_roughness_map, material->metallic_roughness_map);
        SetMap(asset.normal_map, material->normal_map);
        SetMap(asset.occlusion_map, material->occlusion_map);
        SetMap(asset.emissive_map, material->emissive_map);

        return Finish(Cook::SaveAsset(ToPath(path), asset, ToLinks(links)), path);
    }

    COOK_API uint32_t Cook_WriteMesh(const char* path, const CookMesh* mesh, const CookLinks* links)
    {
        if (mesh->vertex_count == 0)
        {
            return Fail("mesh has no vertices");
        }

        if (mesh->index_count == 0)
        {
            return Fail("mesh has no indices");
        }

        if (mesh->index_count % 3 != 0)
        {
            return Fail(std::format("mesh index_count {} is not a multiple of 3", mesh->index_count));
        }

        for (u32 index = 0; index < mesh->index_count; ++index)
        {
            if (mesh->indices[index] >= mesh->vertex_count)
            {
                return Fail(std::format("mesh index {} is {}, past the {} vertices", index, mesh->indices[index], mesh->vertex_count));
            }
        }

        for (u32 index = 0; index < mesh->submesh_count; ++index)
        {
            const CookSubmesh& submesh = mesh->submeshes[index];

            if (submesh.index_count == 0)
            {
                return Fail(std::format("mesh submesh {} has no indices", index));
            }

            if (static_cast<u64>(submesh.first_index) + submesh.index_count > mesh->index_count)
            {
                return Fail(std::format("mesh submesh {} ranges past the {} indices", index, mesh->index_count));
            }

            if (submesh.material_slot >= mesh->material_slot_count)
            {
                return Fail(std::format("mesh submesh {} uses material slot {}, past the {} slots", index, submesh.material_slot, mesh->material_slot_count));
            }
        }

        Mesh asset;
        asset.aabb = EmptyBounds();
        asset.vertex_count = mesh->vertex_count;
        asset.index_count = mesh->index_count;

        std::vector<u8> bulk(static_cast<size_t>(mesh->vertex_count) * sizeof(Vertex) + static_cast<size_t>(mesh->index_count) * sizeof(u32));

        for (u32 index = 0; index < mesh->vertex_count; ++index)
        {
            const float* position = mesh->positions + index * 3;
            const float* normal = mesh->normals + index * 3;
            const float* uv0 = mesh->uv0 + index * 2;
            const float* uv1 = mesh->uv1 + index * 2;
            const float* tangent = mesh->tangents + index * 4;

            Vertex vertex;
            std::memset(&vertex, 0, sizeof(vertex));
            vertex.position = Vector3(position[0], position[1], position[2]);
            vertex.normal = Vector3(normal[0], normal[1], normal[2]);
            vertex.color.data = mesh->colors[index];
            vertex.uv0 = Vector2(uv0[0], uv0[1]);
            vertex.uv1 = Vector2(uv1[0], uv1[1]);
            vertex.tangent = Vector4(tangent[0], tangent[1], tangent[2], tangent[3]);
            std::memcpy(bulk.data() + static_cast<size_t>(index) * sizeof(Vertex), &vertex, sizeof(vertex));

            Grow(asset.aabb, position);
        }

        std::memcpy(bulk.data() + static_cast<size_t>(mesh->vertex_count) * sizeof(Vertex), mesh->indices, static_cast<size_t>(mesh->index_count) * sizeof(u32));

        asset.geometry = { 0, bulk.size() };

        for (u32 index = 0; index < mesh->submesh_count; ++index)
        {
            const CookSubmesh& submesh = mesh->submeshes[index];

            AABB aabb = EmptyBounds();

            for (u32 corner = submesh.first_index; corner < submesh.first_index + submesh.index_count; ++corner)
            {
                Grow(aabb, mesh->positions + mesh->indices[corner] * 3);
            }

            asset.submeshes.push_back({ submesh.first_index, submesh.index_count, aabb, submesh.material_slot });
        }

        for (u32 index = 0; index < mesh->material_slot_count; ++index)
        {
            asset.material_slots.push_back({ mesh->material_slots[index].name, mesh->material_slots[index].material });
        }

        return Finish(Cook::SaveAsset(ToPath(path), asset, ToLinks(links), bulk), path);
    }

    COOK_API uint32_t Cook_WriteFont(const char* path, const CookFont* font, const CookLinks* links)
    {
        if (font->glyph_count != FontGlyphCount)
        {
            return Fail(std::format("font has {} glyphs, expected {}", font->glyph_count, FontGlyphCount));
        }

        Font asset;
        std::memset(&asset, 0, sizeof(asset));
        asset.atlas = font->atlas;
        asset.data.width = font->width;
        asset.data.height = font->height;
        asset.data.scale = font->scale;
        asset.data.range = font->range;
        asset.data.line_height = font->line_height;
        asset.data.ascender = font->ascender;
        asset.data.descender = font->descender;
        asset.data.underline_y = font->underline_y;
        asset.data.underline_thickness = font->underline_thickness;

        for (u32 index = 0; index < FontGlyphCount; ++index)
        {
            const CookFontGlyph& source = font->glyphs[index];
            FontGlyph& glyph = asset.glyphs[index];

            glyph.unicode = source.unicode;
            glyph.advance = source.advance;
            glyph.plane_bounds_left = source.plane_bounds[0];
            glyph.plane_bounds_bottom = source.plane_bounds[1];
            glyph.plane_bounds_right = source.plane_bounds[2];
            glyph.plane_bounds_top = source.plane_bounds[3];
            glyph.atlas_bounds_left = source.atlas_bounds[0];
            glyph.atlas_bounds_bottom = source.atlas_bounds[1];
            glyph.atlas_bounds_right = source.atlas_bounds[2];
            glyph.atlas_bounds_top = source.atlas_bounds[3];
        }

        return Finish(Cook::SaveAsset(ToPath(path), asset, ToLinks(links)), path);
    }

    COOK_API uint32_t Cook_WriteShader(const char* path, const CookShader* shader, const CookLinks* links)
    {
        if (shader->stage > static_cast<u32>(ShaderStage::Compute))
        {
            return Fail(std::format("shader stage {} is not a ShaderStage", shader->stage));
        }

        if (shader->format > static_cast<u32>(ShaderFormat::DXIL))
        {
            return Fail(std::format("shader format {} is not a ShaderFormat", shader->format));
        }

        if (shader->bytecode_size == 0 || shader->bytecode == nullptr)
        {
            return Fail("shader has no bytecode");
        }

        Shader asset;
        asset.stage = static_cast<ShaderStage>(shader->stage);
        asset.format = static_cast<ShaderFormat>(shader->format);
        asset.bytecode.assign(shader->bytecode, shader->bytecode + shader->bytecode_size);

        return Finish(Cook::SaveAsset(ToPath(path), asset, ToLinks(links)), path);
    }

    COOK_API uint32_t Cook_WriteScript(const char* path, const char* name, const char* source, uint64_t source_size, const CookLinks* links)
    {
        Script asset;
        asset.name = name;
        asset.source.assign(source, source_size);

        return Finish(Cook::SaveAsset(ToPath(path), asset, ToLinks(links)), path);
    }

    COOK_API uint32_t Cook_WriteLevel(const char* path, uint32_t max_actors, uint32_t actor_count, const CookLevelComponent* components, uint32_t component_count, const CookLinks* links)
    {
        std::vector<ECS::ImageComponent> image_components;

        for (u32 index = 0; index < component_count; ++index)
        {
            const CookLevelComponent& component = components[index];
            const std::span<const std::byte> data(reinterpret_cast<const std::byte*>(component.data), static_cast<size_t>(component.count) * component.stride);

            image_components.push_back({ component.hash, component.stride, { component.actors, component.count }, data });
        }

        Level asset;
        MemoryWriter writer(asset.image);

        if (!ECS::WriteImage(writer, max_actors, actor_count, image_components))
        {
            return Fail(std::format("a level of {} actors in {} components does not fit {} actors", actor_count, component_count, max_actors));
        }

        return Finish(Cook::SaveAsset(ToPath(path), asset, ToLinks(links)), path);
    }

    COOK_API uint32_t Cook_WriteRegistry(const char* directory, const char* const* paths, uint32_t path_count)
    {
        const std::vector<std::string> relative_paths(paths, paths + path_count);
        std::string error;

        const SaveResult result = Cook::SaveRegistry(ToPath(directory), relative_paths, error);

        if (result == SaveResult::Failed)
        {
            return Fail(std::move(error));
        }

        s_last_error.clear();

        return static_cast<u32>(result);
    }

    COOK_API void* Cook_ReadSchema(const char* path)
    {
        const std::optional<std::vector<u8>> data = ReadFile(ToPath(path));

        if (!data)
        {
            Fail(std::format("failed to read {}", path));
            return nullptr;
        }

        auto schema = std::make_unique<Schema>();
        MemoryReader reader(*data);
        reader << *schema;

        if (reader.IsError())
        {
            Fail(std::format("{} is not a component schema", path));
            return nullptr;
        }

        s_last_error.clear();

        return schema.release();
    }

    COOK_API void Cook_FreeSchema(void* schema)
    {
        delete &ToSchema(schema);
    }

    COOK_API uint32_t Cook_GetSchemaMaxActors(void* schema)
    {
        return ToSchema(schema).max_actors;
    }

    COOK_API uint32_t Cook_GetSchemaComponentCount(void* schema)
    {
        return static_cast<u32>(ToSchema(schema).components.size());
    }

    COOK_API void Cook_GetSchemaComponent(void* schema, uint32_t component, CookSchemaComponent* result)
    {
        const ComponentSchema& source = ToSchema(schema).components[component];

        result->name = source.name.c_str();
        result->hash = source.hash;
        result->stride = source.stride;
        result->capacity = source.capacity;
        result->initial = source.initial.data();
        result->field_count = static_cast<u32>(source.fields.size());
    }

    COOK_API void Cook_GetSchemaField(void* schema, uint32_t component, uint32_t field, CookSchemaField* result)
    {
        const FieldSchema& source = ToSchema(schema).components[component].fields[field];

        result->name = source.name.c_str();
        result->type = source.type.c_str();
        result->offset = source.offset;
        result->enumerator_count = static_cast<u32>(source.enumerators.size());
    }

    COOK_API const char* Cook_GetSchemaEnumerator(void* schema, uint32_t component, uint32_t field, uint32_t enumerator)
    {
        return ToSchema(schema).components[component].fields[field].enumerators[enumerator].c_str();
    }

    COOK_API void Cook_GenerateTangents(const double* positions, const double* normals, const double* uvs, uint32_t vertex_count, const uint32_t* indices, uint32_t index_count, double* tangents)
    {
        Cook::GenerateTangents(positions, normals, uvs, vertex_count, indices, index_count, tangents);
    }

    COOK_API void Cook_EncodeColors(const double* colors, uint32_t component_count, uint32_t color_count, uint32_t* packed)
    {
        Cook::EncodeColors(colors, component_count, color_count, packed);
    }

    COOK_API void Cook_BleedTransparentColor(uint8_t* pixels, uint32_t width, uint32_t height, uint32_t pass_count)
    {
        Cook::BleedTransparentColor(pixels, width, height, pass_count);
    }

    COOK_API void Cook_QuaternionFromEuler(const double* euler, float* quaternion)
    {
        const Math::Quaternion<double> rotation = Math::Quaternion<double>::FromEulerAngles(Math::Vector<double, 3>(euler[0], euler[1], euler[2]));

        for (u32 index = 0; index < 4; ++index)
        {
            quaternion[index] = static_cast<float>(rotation.Data[index]);
        }
    }

    COOK_API bool Cook_OpenChannel(uint64_t handle)
    {
#if defined(_WIN32)
        const HANDLE channel = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(handle));

        if (GetFileType(channel) != FILE_TYPE_PIPE)
        {
            return false;
        }

        s_channel = channel;

        return true;
#else
        return false;
#endif
    }

    COOK_API void Cook_SendTaskStarted(const char* source)
    {
        CookEvent event;
        event.type = CookEventType::TaskStarted;
        event.source = source;

        Send(event);
    }

    COOK_API void Cook_SendTaskFinished(const char* source, bool failed, const char* detail, float duration)
    {
        CookEvent event;
        event.type = CookEventType::TaskFinished;
        event.source = source;
        event.failed = failed;
        event.detail = detail;
        event.duration = duration;

        Send(event);
    }

    COOK_API void Cook_SendDiagnostic(uint32_t severity, const char* file, uint32_t line, uint32_t column, const char* code, const char* message)
    {
        CookEvent event;
        event.type = CookEventType::Diagnostic;
        event.severity = static_cast<Log::Level>((std::min)(severity, 2u));
        event.source = file;
        event.line = line;
        event.column = column;
        event.code = code;
        event.message = message;

        Send(event);
    }

    COOK_API void Cook_SendSessionFinished(uint32_t failed_count, float duration)
    {
        CookEvent event;
        event.type = CookEventType::SessionFinished;
        event.count = failed_count;
        event.duration = duration;

        Send(event);
    }

    COOK_API void* Cook_BeginWatch(const char* directory)
    {
        return new Watch(ToPath(directory));
    }

    COOK_API const char* Cook_PollWatch(void* watch)
    {
        Watch& state = *static_cast<Watch*>(watch);
        state.lines.clear();

        for (const std::string& path : state.watcher.TakeChanges())
        {
            state.lines += '+' + path + '\n';
        }

        for (const std::string& path : state.watcher.TakeRemovals())
        {
            state.lines += '-' + path + '\n';
        }

        return state.lines.c_str();
    }

    COOK_API void Cook_EndWatch(void* watch)
    {
        delete static_cast<Watch*>(watch);
    }
}
