#include <algorithm>
#include <cstddef>
#include <cstring>
#include <format>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <AudioTypes.h>
#include <ECSTypes.h>
#include <ECSUtils.h>
#include <GraphicsTypes.h>
#include <Utils/DirectoryWatcher.h>
#include <VMTypes.h>

#include "AssetCompilerUtils.h"

extern "C"
{
#include "AssetCompiler.h"
}

static_assert(sizeof(Vertex) == 60 && offsetof(Vertex, normal) == 12 && offsetof(Vertex, color) == 24 && offsetof(Vertex, uv0) == 28 && offsetof(Vertex, uv1) == 36 && offsetof(Vertex, tangent) == 44);
static_assert(sizeof(FontGlyph) == sizeof(AssetCompilerGlyph) && sizeof(FontData) == sizeof(AssetCompilerFont::metrics));

struct AssetVersion
{
    std::string_view name;
    u32 version;
};

static constexpr AssetVersion AssetVersions[] =
{
    { Mesh::AssetName, Mesh::AssetVersion },
    { Bitmap::AssetName, Bitmap::AssetVersion },
    { Material::AssetName, Material::AssetVersion },
    { Font::AssetName, Font::AssetVersion },
    { Level::AssetName, Level::AssetVersion },
    { Script::AssetName, Script::AssetVersion },
    { Shader::AssetName, Shader::AssetVersion },
    { AudioClip::AssetName, AudioClip::AssetVersion }
};

static thread_local std::string s_last_error;

static u32 Fail(std::string message)
{
    s_last_error = std::move(message);
    return 0;
}

static std::filesystem::path ToPath(const char* path)
{
    return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(path)));
}

template<typename T>
static u32 Save(const char* path, T& asset, const AssetCompilerLinks* links, std::span<const u8> bulk = {})
{
    AssetCompiler::Links native;

    if (links != nullptr)
    {
        native = { { links->dependencies, links->dependency_count }, { links->streamed_dependencies, links->streamed_dependency_count } };
    }

    const SaveResult result = AssetCompiler::SaveAsset(ToPath(path), asset, native, bulk);

    if (result == SaveResult::Failed)
    {
        return Fail(std::format("failed to write {}", path));
    }

    s_last_error.clear();

    return static_cast<u32>(result);
}

static void Grow(AABB& aabb, const float* position)
{
    for (u32 axis = 0; axis < 3; ++axis)
    {
        aabb.min.data[axis] = (std::min)(aabb.min.data[axis], position[axis]);
        aabb.max.data[axis] = (std::max)(aabb.max.data[axis], position[axis]);
    }
}

static AABB Bounds(const AssetCompilerMesh& mesh, u32 first_index, u32 index_count)
{
    AABB aabb;
    aabb.min = Vector3((std::numeric_limits<float>::max)());
    aabb.max = Vector3(std::numeric_limits<float>::lowest());

    for (u32 corner = first_index; corner < first_index + index_count; ++corner)
    {
        Grow(aabb, mesh.positions + mesh.indices[corner] * 3);
    }

    return aabb;
}

static std::string ValidateMesh(const AssetCompilerMesh& mesh)
{
    if (mesh.vertex_count == 0 || mesh.index_count == 0 || mesh.index_count % 3 != 0)
    {
        return std::format("a mesh of {} vertices cannot have {} indices", mesh.vertex_count, mesh.index_count);
    }

    if (std::any_of(mesh.indices, mesh.indices + mesh.index_count, [&](u32 index) { return index >= mesh.vertex_count; }))
    {
        return std::format("a mesh index is past the {} vertices", mesh.vertex_count);
    }

    for (u32 index = 0; index < mesh.submesh_count; ++index)
    {
        const AssetCompilerSubmesh& submesh = mesh.submeshes[index];

        if (submesh.index_count == 0 || static_cast<u64>(submesh.first_index) + submesh.index_count > mesh.index_count || submesh.material_slot >= mesh.material_slot_count)
        {
            return std::format("mesh submesh {} is out of range", index);
        }
    }

    return {};
}

static const Schema& ToSchema(void* schema)
{
    return *static_cast<const Schema*>(schema);
}

extern "C"
{
    const char* AssetCompiler_GetLastError(void)
    {
        return s_last_error.c_str();
    }

    uint64_t AssetCompiler_HashName(const char* name)
    {
        return HashName(name);
    }

    uint32_t AssetCompiler_GetAssetVersion(const char* type_name)
    {
        const auto found = std::ranges::find(AssetVersions, std::string_view(type_name), &AssetVersion::name);

        return found != std::end(AssetVersions) ? found->version : 0;
    }

    void AssetCompiler_GetFontGlyphRange(uint32_t* first, uint32_t* count)
    {
        *first = FontFirstGlyph;
        *count = FontGlyphCount;
    }

    void AssetCompiler_QuaternionFromEuler(const double* euler, float* quaternion)
    {
        const Math::Quaternion<double> rotation = Math::Quaternion<double>::FromEulerAngles(Vector3d(euler[0], euler[1], euler[2]));

        std::ranges::transform(rotation.Data, quaternion, [](double value) { return static_cast<float>(value); });
    }

    uint32_t AssetCompiler_WriteBitmap(const char* path, const AssetCompilerBitmap* bitmap, const AssetCompilerLinks* links)
    {
        if (bitmap->format > static_cast<u32>(BitmapFormat::BC7) || bitmap->texel_size == 0)
        {
            return Fail(std::format("a bitmap of format {} cannot have {} bytes of texels", bitmap->format, bitmap->texel_size));
        }

        if ((bitmap->flags & ~AllBitmapFlags) != 0)
        {
            return Fail(std::format("a bitmap cannot have the flags {:#x}", bitmap->flags & ~AllBitmapFlags));
        }

        Bitmap asset;
        asset.width = bitmap->width;
        asset.height = bitmap->height;
        asset.format = static_cast<BitmapFormat>(bitmap->format);
        asset.mip_count = bitmap->mip_count;
        asset.flags = static_cast<BitmapFlags>(bitmap->flags);
        asset.texels = { 0, bitmap->texel_size };

        // The runtime finds each mip by this layout, in the texture upload and in cpu_texels.
        const u64 expected = GetBitmapMipOffset(asset, asset.mip_count);

        if (asset.mip_count == 0 || bitmap->texel_size != expected)
        {
            return Fail(std::format("a {}x{} bitmap of format {} with {} mips has {} bytes of texels, not {}", asset.width, asset.height, bitmap->format, asset.mip_count, expected, bitmap->texel_size));
        }

        return Save(path, asset, links, { bitmap->texels, bitmap->texel_size });
    }

    uint32_t AssetCompiler_WriteMaterial(const char* path, const AssetCompilerMaterial* material, const AssetCompilerLinks* links)
    {
        Material asset;
        std::memset(&asset, 0, sizeof(asset));
        asset.parameters.base_color = Vector4(material->base_color[0], material->base_color[1], material->base_color[2], material->base_color[3]);
        asset.parameters.emissive = Vector3(material->emissive[0], material->emissive[1], material->emissive[2]);
        asset.parameters.metallic = material->metallic;
        asset.parameters.roughness = material->roughness;
        asset.parameters.normal_scale = material->normal_scale;
        asset.parameters.occlusion_strength = material->occlusion_strength;

        MaterialMap* maps[] = { &asset.base_color_map, &asset.metallic_roughness_map, &asset.normal_map, &asset.occlusion_map, &asset.emissive_map };

        for (u32 index = 0; index < std::size(maps); ++index)
        {
            const AssetCompilerMaterialMap& source = material->maps[index];

            if (source.uv_set >= 2 || source.color_space > static_cast<u8>(ColorSpace::SRGB))
            {
                return Fail(std::format("material map {} has UV set {} and color space {}", index, source.uv_set, source.color_space));
            }

            maps[index]->bitmap = source.bitmap;
            maps[index]->uv_scale = source.uv_scale;
            maps[index]->uv_set = source.uv_set;
            maps[index]->color_space = static_cast<ColorSpace>(source.color_space);
        }

        return Save(path, asset, links);
    }

    uint32_t AssetCompiler_WriteMesh(const char* path, const AssetCompilerMesh* mesh, const AssetCompilerLinks* links)
    {
        if (std::string error = ValidateMesh(*mesh); !error.empty())
        {
            return Fail(std::move(error));
        }

        Mesh asset;
        asset.aabb = Bounds(*mesh, 0, mesh->index_count);
        asset.vertex_count = mesh->vertex_count;
        asset.index_count = mesh->index_count;

        const size_t vertex_size = static_cast<size_t>(mesh->vertex_count) * sizeof(Vertex);
        std::vector<u8> bulk(vertex_size + static_cast<size_t>(mesh->index_count) * sizeof(u32));

        for (u32 index = 0; index < mesh->vertex_count; ++index)
        {
            const float* position = mesh->positions + index * 3;
            const float* normal = mesh->normals + index * 3;
            const float* uv0 = mesh->uv0 + index * 2;
            const float* uv1 = mesh->uv1 + index * 2;
            const float* tangent = mesh->tangents + index * 4;

            Vertex vertex;
            vertex.position = Vector3(position[0], position[1], position[2]);
            vertex.normal = Vector3(normal[0], normal[1], normal[2]);
            vertex.color.data = mesh->colors[index];
            vertex.uv0 = Vector2(uv0[0], uv0[1]);
            vertex.uv1 = Vector2(uv1[0], uv1[1]);
            vertex.tangent = Vector4(tangent[0], tangent[1], tangent[2], tangent[3]);
            std::memcpy(bulk.data() + index * sizeof(Vertex), &vertex, sizeof(vertex));
        }

        std::memcpy(bulk.data() + vertex_size, mesh->indices, static_cast<size_t>(mesh->index_count) * sizeof(u32));
        asset.geometry = { 0, bulk.size() };

        for (u32 index = 0; index < mesh->submesh_count; ++index)
        {
            const AssetCompilerSubmesh& submesh = mesh->submeshes[index];

            asset.submeshes.push_back({ submesh.first_index, submesh.index_count, Bounds(*mesh, submesh.first_index, submesh.index_count), submesh.material_slot });
        }

        for (u32 index = 0; index < mesh->material_slot_count; ++index)
        {
            asset.material_slots.push_back({ mesh->material_slots[index].name, mesh->material_slots[index].material });
        }

        return Save(path, asset, links, bulk);
    }

    uint32_t AssetCompiler_WriteFont(const char* path, const AssetCompilerFont* font, const AssetCompilerLinks* links)
    {
        if (font->glyph_count != FontGlyphCount)
        {
            return Fail(std::format("a font has {} glyphs, not {}", FontGlyphCount, font->glyph_count));
        }

        Font asset;
        std::memset(&asset, 0, sizeof(asset));
        asset.atlas = font->atlas;
        std::memcpy(&asset.data, font->metrics, sizeof(asset.data));
        std::memcpy(asset.glyphs, font->glyphs, sizeof(asset.glyphs));

        return Save(path, asset, links);
    }

    uint32_t AssetCompiler_WriteShader(const char* path, const AssetCompilerShader* shader, const AssetCompilerLinks* links)
    {
        if (shader->stage > static_cast<u32>(ShaderStage::Compute) || shader->format > static_cast<u32>(ShaderFormat::DXIL) || shader->bytecode_size == 0)
        {
            return Fail(std::format("a shader of stage {} and format {} cannot have {} bytes", shader->stage, shader->format, shader->bytecode_size));
        }

        Shader asset;
        asset.stage = static_cast<ShaderStage>(shader->stage);
        asset.format = static_cast<ShaderFormat>(shader->format);
        asset.bytecode.assign(shader->bytecode, shader->bytecode + shader->bytecode_size);

        return Save(path, asset, links);
    }

    // Encodes the samples as the clip's compression asks, which the runtime decodes as it reads them.
    uint32_t AssetCompiler_WriteAudioClip(const char* path, const AssetCompilerAudioClip* clip, const AssetCompilerLinks* links)
    {
        if (clip->channel_count == 0 || clip->channel_count > MaxAudioChannels || clip->sample_rate == 0 || clip->frame_count == 0
            || clip->compression > static_cast<u32>(AudioCompression::Qoa))
        {
            return Fail(std::format("a clip of {} channels at {} Hz cannot have {} frames with compression {}", clip->channel_count, clip->sample_rate, clip->frame_count, clip->compression));
        }

        AudioClip asset;
        asset.sample_rate = clip->sample_rate;
        asset.channel_count = clip->channel_count;
        asset.frame_count = clip->frame_count;
        asset.compression = static_cast<AudioCompression>(clip->compression);

        const std::span<const i16> samples(clip->samples, clip->frame_count * clip->channel_count);
        const bool qoa = asset.compression == AudioCompression::Qoa;
        std::vector<u8> bulk(qoa ? GetQoaSize(asset.frame_count, asset.channel_count) : samples.size_bytes());

        if (qoa)
        {
            EncodeQoa(samples, asset.channel_count, bulk);
        }
        else
        {
            std::memcpy(bulk.data(), samples.data(), bulk.size());
        }

        asset.samples = { 0, bulk.size() };

        return Save(path, asset, links, bulk);
    }

    uint32_t AssetCompiler_WriteScript(const char* path, const char* name, const char* source, uint64_t source_size, const AssetCompilerLinks* links)
    {
        Script asset{ name, std::string(source, source_size) };

        return Save(path, asset, links);
    }

    uint32_t AssetCompiler_WriteLevel(const char* path, uint32_t max_actors, uint32_t actor_count, const AssetCompilerLevelComponent* components, uint32_t component_count, const AssetCompilerLinks* links)
    {
        std::vector<ECS::ImageComponent> image_components;

        for (const AssetCompilerLevelComponent& component : std::span(components, component_count))
        {
            const size_t size = static_cast<size_t>(component.count) * component.stride;

            image_components.push_back({ component.hash, component.stride, { component.actors, component.count }, { reinterpret_cast<const std::byte*>(component.data), size } });
        }

        Level asset;
        MemoryWriter writer(asset.image);

        if (!ECS::WriteImage(writer, max_actors, actor_count, image_components))
        {
            return Fail(std::format("a level of {} actors does not fit {}", actor_count, max_actors));
        }

        return Save(path, asset, links);
    }

    uint32_t AssetCompiler_WriteRegistry(const char* directory, const char* const* paths, uint32_t path_count)
    {
        const std::vector<std::string> relative_paths(paths, paths + path_count);
        std::string error;

        const SaveResult result = AssetCompiler::SaveRegistry(ToPath(directory), relative_paths, error);

        if (result == SaveResult::Failed)
        {
            return Fail(std::move(error));
        }

        s_last_error.clear();

        return static_cast<u32>(result);
    }

    uint32_t AssetCompiler_WritePackage(const char* directory, const char* package)
    {
        std::string error;

        const SaveResult result = AssetCompiler::SavePackage(ToPath(directory), ToPath(package), error);

        if (result == SaveResult::Failed)
        {
            return Fail(std::move(error));
        }

        s_last_error.clear();

        return static_cast<u32>(result);
    }

    void* AssetCompiler_ReadSchema(const char* path, uint32_t* max_actors)
    {
        std::vector<u8> data;
        auto schema = std::make_unique<Schema>();

        if (!TryLoadFile(ToPath(path), data))
        {
            Fail(std::format("failed to read {}", path));
            return nullptr;
        }

        MemoryReader reader(data);
        reader << *schema;

        if (reader.IsError())
        {
            Fail(std::format("{} is not a component schema", path));
            return nullptr;
        }

        *max_actors = schema->max_actors;

        return schema.release();
    }

    void AssetCompiler_FreeSchema(void* schema)
    {
        delete static_cast<Schema*>(schema);
    }

    bool AssetCompiler_GetComponent(void* schema, uint32_t component, AssetCompilerComponent* result)
    {
        const std::vector<ComponentSchema>& components = ToSchema(schema).components;

        if (component >= components.size())
        {
            return false;
        }

        const ComponentSchema& source = components[component];
        *result = { source.name.c_str(), source.hash, source.stride, source.capacity, source.initial.data() };

        return true;
    }

    bool AssetCompiler_GetField(void* schema, uint32_t component, uint32_t field, AssetCompilerField* result)
    {
        const std::vector<FieldSchema>& fields = ToSchema(schema).components[component].fields;

        if (field >= fields.size())
        {
            return false;
        }

        *result = { fields[field].name.c_str(), fields[field].type.c_str(), fields[field].offset };

        return true;
    }

    const char* AssetCompiler_GetEnumerator(void* schema, uint32_t component, uint32_t field, uint32_t enumerator)
    {
        const std::vector<std::string>& enumerators = ToSchema(schema).components[component].fields[field].enumerators;

        return enumerator < enumerators.size() ? enumerators[enumerator].c_str() : nullptr;
    }

    void* AssetCompiler_BeginWatch(const char* directory)
    {
        return new DirectoryWatcher(ToPath(directory));
    }

    bool AssetCompiler_PollWatch(void* watch)
    {
        DirectoryWatcher& watcher = *static_cast<DirectoryWatcher*>(watch);
        const bool changed = !watcher.TakeChanges().empty();

        return !watcher.TakeRemovals().empty() || changed;
    }

    void AssetCompiler_EndWatch(void* watch)
    {
        delete static_cast<DirectoryWatcher*>(watch);
    }
}
