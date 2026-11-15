// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <stdint.h>

#define COOK_API
extern "C"
{
#include <CookBridge.inl>
}

#include <Archive.h>
#include <AssetFormat.h>
#include <CookProtocol.h>
#include <ECSImage.h>
#include <ECSSchema.h>
#include <ECSTypes.h>
#include <GraphicsTypes.h>
#include <Hash.h>
#include <Utils/File.h>
#include <VMTypes.h>

static const std::filesystem::path Directory(COOK_TEST_DIRECTORY);

static std::string Path(const char* name)
{
    return (Directory / name).string();
}

static std::vector<u8> ReadAll(const std::string& path)
{
    return LoadFile(path.c_str());
}

static std::string LastError()
{
    return Cook_GetLastError();
}

static CookLinks MakeLinks(const std::vector<u64>& dependencies, const std::vector<u64>& streamed)
{
    return { dependencies.data(), static_cast<u32>(dependencies.size()), streamed.data(), static_cast<u32>(streamed.size()) };
}

template<typename T>
struct Cooked
{
    AssetHeader header;
    T asset;
    u64 payload_size = 0;
    std::vector<u8> bulk;
};

template<typename T>
static Cooked<T> Parse(const std::string& path)
{
    const std::vector<u8> data = ReadAll(path);

    Cooked<T> cooked;
    MemoryReader reader(data);
    reader << cooked.header;
    assert(!reader.IsError());
    assert(cooked.header.magic == T::AssetMagic);
    assert(cooked.header.version == T::AssetVersion);
    assert(cooked.header.bulk_size <= data.size());

    SerializeAssetPayload(reader, cooked.asset);
    assert(!reader.IsError());

    const u64 header_size = 24 + 8 * (cooked.header.dependencies.size() + cooked.header.streamed_dependencies.size());
    cooked.payload_size = data.size() - cooked.header.bulk_size - header_size;
    cooked.bulk.assign(data.end() - static_cast<std::ptrdiff_t>(cooked.header.bulk_size), data.end());

    return cooked;
}

static void TestBitmap()
{
    const std::string path = Path("Textures/Bitmap.bitmap");
    const std::vector<u8> texels = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    const std::vector<u64> dependencies = { 11, 22 };
    const std::vector<u64> streamed = { 33 };
    const CookLinks links = MakeLinks(dependencies, streamed);

    const CookBitmap bitmap = { 2, 2, 0, 1, texels.data(), texels.size() };
    assert(Cook_WriteBitmap(path.c_str(), &bitmap, &links) == 1);
    assert(Cook_WriteBitmap(path.c_str(), &bitmap, &links) == 2);

    const Cooked<Bitmap> cooked = Parse<Bitmap>(path);
    assert(cooked.header.dependencies == dependencies);
    assert(cooked.header.streamed_dependencies == streamed);
    assert(cooked.header.bulk_size == texels.size());
    assert(cooked.payload_size == 8 + sizeof(Bitmap));
    assert(cooked.asset.width == 2 && cooked.asset.height == 2);
    assert(cooked.asset.format == BitmapFormat::RGBA8);
    assert(cooked.asset.mip_count == 1);
    assert(cooked.asset.texels.offset == 0 && cooked.asset.texels.size == texels.size());
    assert(cooked.bulk == texels);

    assert(!std::filesystem::exists(path + ".tmp"));
}

static void TestMaterial()
{
    const std::string path = Path("Materials/Material.material");
    const std::vector<u64> streamed = { 77 };
    const CookLinks links = MakeLinks({}, streamed);

    const CookMaterial material =
    {
        { 0.1f, 0.2f, 0.3f, 0.4f }, { 0.5f, 0.6f, 0.7f }, 0.8f, 0.9f, 1.1f, 1.2f,
        { 100, 1.0f, 0, 1 }, { 101, 2.0f, 1, 0 }, { 102, 3.0f, 0, 0 }, { 103, 4.0f, 1, 1 }, { 104, 5.0f, 0, 1 }
    };

    assert(Cook_WriteMaterial(path.c_str(), &material, &links) == 1);
    assert(Cook_WriteMaterial(path.c_str(), &material, &links) == 2);

    const Cooked<Material> cooked = Parse<Material>(path);
    assert(cooked.header.dependencies.empty());
    assert(cooked.header.streamed_dependencies == streamed);
    assert(cooked.header.bulk_size == 0);
    assert(cooked.payload_size == 8 + sizeof(Material));

    const MaterialParameters& parameters = cooked.asset.parameters;
    assert(parameters.base_color.x == 0.1f && parameters.base_color.y == 0.2f && parameters.base_color.z == 0.3f && parameters.base_color.w == 0.4f);
    assert(parameters.emissive.x == 0.5f && parameters.emissive.y == 0.6f && parameters.emissive.z == 0.7f);
    assert(parameters.metallic == 0.8f && parameters.roughness == 0.9f);
    assert(parameters.normal_scale == 1.1f && parameters.occlusion_strength == 1.2f);
    assert(parameters.padding == 0);

    const MaterialMap maps[] = { cooked.asset.base_color_map, cooked.asset.metallic_roughness_map, cooked.asset.normal_map, cooked.asset.occlusion_map, cooked.asset.emissive_map };
    const CookMaterialMap* inputs[] = { &material.base_color_map, &material.metallic_roughness_map, &material.normal_map, &material.occlusion_map, &material.emissive_map };

    for (u32 index = 0; index < 5; ++index)
    {
        assert(maps[index].bitmap == inputs[index]->bitmap);
        assert(maps[index].uv_scale == inputs[index]->uv_scale);
        assert(maps[index].uv_set == inputs[index]->uv_set);
        assert(static_cast<u8>(maps[index].color_space) == inputs[index]->color_space);
    }
}

struct QuadData
{
    float positions[12] = { 0, 0, 0, 2, 0, 1, 2, 1, 2, 0, 3, 3 };
    float normals[12] = { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 };
    uint32_t colors[4] = { 0xFF0000FFu, 0xFF00FF00u, 0xFFFF0000u, 0xFFFFFFFFu };
    float uv0[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
    float uv1[8] = { 0.5f, 0.5f, 0.25f, 0.25f, 0.75f, 0.75f, 1, 1 };
    float tangents[16] = { 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, -1, 1, 0, 0, -1 };
    uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    CookSubmesh submeshes[2] = { { 0, 3, 0 }, { 3, 3, 1 } };
    CookMaterialSlot slots[2] = { { 5, 6 }, { 0, 0 } };

    CookMesh Describe() const
    {
        return { 4, positions, normals, colors, uv0, uv1, tangents, 6, indices, 2, submeshes, 2, slots };
    }
};

static void TestMesh()
{
    const std::string path = Path("Models/Quad.model");
    const std::vector<u64> dependencies = { 6 };
    const CookLinks links = MakeLinks(dependencies, {});

    const QuadData quad;
    const CookMesh mesh = quad.Describe();
    assert(Cook_WriteMesh(path.c_str(), &mesh, &links) == 1);
    assert(Cook_WriteMesh(path.c_str(), &mesh, &links) == 2);

    const Cooked<Mesh> cooked = Parse<Mesh>(path);
    assert(cooked.header.dependencies == dependencies);
    assert(cooked.header.bulk_size == 4 * 60 + 6 * 4);
    assert(cooked.bulk.size() == 4 * 60 + 6 * 4);
    assert(cooked.asset.vertex_count == 4 && cooked.asset.index_count == 6);
    assert(cooked.asset.geometry.offset == 0 && cooked.asset.geometry.size == cooked.bulk.size());

    assert(cooked.asset.aabb.min.x == 0 && cooked.asset.aabb.min.y == 0 && cooked.asset.aabb.min.z == 0);
    assert(cooked.asset.aabb.max.x == 2 && cooked.asset.aabb.max.y == 3 && cooked.asset.aabb.max.z == 3);

    assert(cooked.asset.submeshes.size() == 2);
    assert(cooked.asset.submeshes[0].first_index == 0 && cooked.asset.submeshes[0].index_count == 3 && cooked.asset.submeshes[0].material_slot == 0);
    assert(cooked.asset.submeshes[0].aabb.min.x == 0 && cooked.asset.submeshes[0].aabb.min.y == 0 && cooked.asset.submeshes[0].aabb.min.z == 0);
    assert(cooked.asset.submeshes[0].aabb.max.x == 2 && cooked.asset.submeshes[0].aabb.max.y == 1 && cooked.asset.submeshes[0].aabb.max.z == 2);
    assert(cooked.asset.submeshes[1].first_index == 3 && cooked.asset.submeshes[1].index_count == 3 && cooked.asset.submeshes[1].material_slot == 1);
    assert(cooked.asset.submeshes[1].aabb.min.x == 0 && cooked.asset.submeshes[1].aabb.min.y == 0 && cooked.asset.submeshes[1].aabb.min.z == 0);
    assert(cooked.asset.submeshes[1].aabb.max.x == 2 && cooked.asset.submeshes[1].aabb.max.y == 3 && cooked.asset.submeshes[1].aabb.max.z == 3);

    assert(cooked.asset.material_slots.size() == 2);
    assert(cooked.asset.material_slots[0].name == 5 && cooked.asset.material_slots[0].material == 6);
    assert(cooked.asset.material_slots[1].name == 0 && cooked.asset.material_slots[1].material == 0);

    Vertex vertices[4];
    std::memcpy(vertices, cooked.bulk.data(), sizeof(vertices));
    assert(vertices[2].position.x == 2 && vertices[2].position.y == 1 && vertices[2].position.z == 2);
    assert(vertices[3].normal.z == 1);
    assert(vertices[1].color.data == 0xFF00FF00u);
    assert(vertices[1].uv0.x == 1 && vertices[1].uv0.y == 0);
    assert(vertices[1].uv1.x == 0.25f && vertices[1].uv1.y == 0.25f);
    assert(vertices[3].tangent.w == -1);

    uint32_t indices[6];
    std::memcpy(indices, cooked.bulk.data() + sizeof(vertices), sizeof(indices));
    assert(std::memcmp(indices, quad.indices, sizeof(indices)) == 0);
}

static void TestFont()
{
    const std::string path = Path("Fonts/Font.font");
    const std::vector<u64> dependencies = { 9 };
    const CookLinks links = MakeLinks(dependencies, {});

    std::vector<CookFontGlyph> glyphs(95);

    for (u32 index = 0; index < glyphs.size(); ++index)
    {
        const float base = static_cast<float>(index);
        glyphs[index] = { 32 + index, base, { base + 1, base + 2, base + 3, base + 4 }, { base + 5, base + 6, base + 7, base + 8 } };
    }

    const CookFont font = { 9, 512, 256, 32, 4, 1.2f, 0.9f, -0.3f, -0.1f, 0.05f, glyphs.data(), 95 };
    assert(Cook_WriteFont(path.c_str(), &font, &links) == 1);
    assert(Cook_WriteFont(path.c_str(), &font, &links) == 2);

    const Cooked<Font> cooked = Parse<Font>(path);
    assert(cooked.header.dependencies == dependencies);
    assert(cooked.payload_size == 8 + sizeof(Font));
    assert(cooked.asset.atlas == 9);
    assert(cooked.asset.data.width == 512 && cooked.asset.data.height == 256 && cooked.asset.data.scale == 32 && cooked.asset.data.range == 4);
    assert(cooked.asset.data.line_height == 1.2f && cooked.asset.data.ascender == 0.9f && cooked.asset.data.descender == -0.3f);
    assert(cooked.asset.data.underline_y == -0.1f && cooked.asset.data.underline_thickness == 0.05f);

    for (u32 index = 0; index < glyphs.size(); ++index)
    {
        const FontGlyph& glyph = cooked.asset.glyphs[index];
        const float base = static_cast<float>(index);

        assert(glyph.unicode == 32 + index && glyph.advance == base);
        assert(glyph.plane_bounds_left == base + 1 && glyph.plane_bounds_bottom == base + 2 && glyph.plane_bounds_right == base + 3 && glyph.plane_bounds_top == base + 4);
        assert(glyph.atlas_bounds_left == base + 5 && glyph.atlas_bounds_bottom == base + 6 && glyph.atlas_bounds_right == base + 7 && glyph.atlas_bounds_top == base + 8);
    }
}

static void TestScript()
{
    const std::string path = Path("Scripts/Main.lua.script");
    const std::string name = "Scripts/Main.lua";
    const std::string source = "print(1)\n";

    assert(Cook_WriteScript(path.c_str(), name.c_str(), source.c_str(), source.size(), nullptr) == 1);
    assert(Cook_WriteScript(path.c_str(), name.c_str(), source.c_str(), source.size(), nullptr) == 2);

    const Cooked<Script> cooked = Parse<Script>(path);
    assert(cooked.header.dependencies.empty() && cooked.header.streamed_dependencies.empty());
    assert(cooked.asset.name == name);
    assert(cooked.asset.source == source);
}

static void TestShader()
{
    const std::string path = Path("Shaders/Shader.frag.shader");
    const std::vector<u8> bytecode = { 3, 2, 35, 7, 0, 0, 1, 0, 11, 0, 0, 0 };
    const std::vector<u64> dependencies = { 5 };
    const CookLinks links = MakeLinks(dependencies, {});

    const CookShader shader = { 1, 0, bytecode.data(), bytecode.size() };
    assert(Cook_WriteShader(path.c_str(), &shader, &links) == 1);
    assert(Cook_WriteShader(path.c_str(), &shader, &links) == 2);

    const Cooked<Shader> cooked = Parse<Shader>(path);
    assert(cooked.header.dependencies == dependencies);
    assert(cooked.header.streamed_dependencies.empty());
    assert(cooked.header.bulk_size == 0);
    assert(cooked.payload_size == 1 + 1 + 4 + bytecode.size());
    assert(cooked.asset.stage == ShaderStage::Fragment);
    assert(cooked.asset.format == ShaderFormat::SPIRV);
    assert(cooked.asset.bytecode == bytecode);

    const CookShader dxil = { 2, 1, bytecode.data(), bytecode.size() };
    assert(Cook_WriteShader(path.c_str(), &dxil, nullptr) == 1);

    const Cooked<Shader> replaced = Parse<Shader>(path);
    assert(replaced.header.dependencies.empty());
    assert(replaced.asset.stage == ShaderStage::Compute);
    assert(replaced.asset.format == ShaderFormat::DXIL);
}

static Schema MakeSchema()
{
    Schema schema;
    schema.max_actors = 64;

    ComponentSchema& light = schema.components.emplace_back();
    light.name = "light";
    light.hash = HashName("light");
    light.stride = 8;
    light.capacity = 16;
    light.initial = { 1, 2, 3, 4, 5, 6, 7, 8 };
    light.fields = { { "type", "uint8_t", 0, { "directional", "point" } }, { "intensity", "float", 4, {} } };

    ComponentSchema& tag = schema.components.emplace_back();
    tag.name = "tag";
    tag.hash = HashName("tag");
    tag.capacity = 1;

    return schema;
}

static void TestSchema()
{
    const std::filesystem::path path = Directory / "Schema/Components.schema";

    Schema schema = MakeSchema();
    std::vector<u8> bytes;
    MemoryWriter writer(bytes);
    writer << schema;
    assert(SaveFileAtomic(path, bytes) == SaveResult::Written);

    void* handle = Cook_ReadSchema(path.string().c_str());
    assert(handle != nullptr);
    assert(Cook_GetSchemaMaxActors(handle) == 64);
    assert(Cook_GetSchemaComponentCount(handle) == 2);

    CookSchemaComponent component = {};
    Cook_GetSchemaComponent(handle, 0, &component);
    assert(std::string(component.name) == "light" && component.hash == HashName("light"));
    assert(component.stride == 8 && component.capacity == 16 && component.field_count == 2);
    assert(std::memcmp(component.initial, schema.components[0].initial.data(), 8) == 0);

    CookSchemaField field = {};
    Cook_GetSchemaField(handle, 0, 0, &field);
    assert(std::string(field.name) == "type" && std::string(field.type) == "uint8_t");
    assert(field.offset == 0 && field.enumerator_count == 2);
    assert(std::string(Cook_GetSchemaEnumerator(handle, 0, 0, 0)) == "directional");
    assert(std::string(Cook_GetSchemaEnumerator(handle, 0, 0, 1)) == "point");

    Cook_GetSchemaField(handle, 0, 1, &field);
    assert(std::string(field.name) == "intensity" && std::string(field.type) == "float");
    assert(field.offset == 4 && field.enumerator_count == 0);

    Cook_GetSchemaComponent(handle, 1, &component);
    assert(std::string(component.name) == "tag" && component.stride == 0 && component.capacity == 1 && component.field_count == 0);

    Cook_FreeSchema(handle);

    assert(Cook_ReadSchema(Path("Schema/Missing.schema").c_str()) == nullptr && !LastError().empty());

    std::vector<u8> foreign = bytes;
    foreign[0] ^= 1;
    const std::filesystem::path foreign_path = Directory / "Schema/Foreign.schema";
    assert(SaveFileAtomic(foreign_path, foreign) == SaveResult::Written);
    assert(Cook_ReadSchema(foreign_path.string().c_str()) == nullptr && !LastError().empty());

    const std::vector<u8> truncated(bytes.begin(), bytes.begin() + 20);
    const std::filesystem::path truncated_path = Directory / "Schema/Truncated.schema";
    assert(SaveFileAtomic(truncated_path, truncated) == SaveResult::Written);
    assert(Cook_ReadSchema(truncated_path.string().c_str()) == nullptr && !LastError().empty());
}

static void TestLevel()
{
    const std::string path = Path("Levels/Level.level");
    const std::vector<u64> dependencies = { 5 };
    const CookLinks links = MakeLinks(dependencies, {});

    const Schema schema = MakeSchema();
    const std::vector<u32> light_actors = { 0, 2 };
    const std::vector<u8> light_data = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    const std::vector<u32> tag_actors = { 1 };

    const CookLevelComponent components[] =
    {
        { HashName("tag"), 0, 1, tag_actors.data(), nullptr },
        { HashName("light"), 8, 2, light_actors.data(), light_data.data() },
    };

    assert(Cook_WriteLevel(path.c_str(), 64, 3, components, 2, &links) == 1);
    assert(Cook_WriteLevel(path.c_str(), 64, 3, components, 2, &links) == 2);

    const ECS::ImageComponent image[] =
    {
        { HashName("light"), 8, light_actors, std::as_bytes(std::span(light_data)) },
        { HashName("tag"), 0, tag_actors, {} },
    };

    std::vector<u8> expected;
    MemoryWriter writer(expected);
    assert(ECS::WriteImage(writer, 64, 3, image));

    const Cooked<Level> cooked = Parse<Level>(path);
    assert(cooked.header.dependencies == dependencies);
    assert(cooked.header.bulk_size == 0);
    assert(cooked.asset.image == expected);
    assert(cooked.payload_size == 4 + expected.size());

    assert(Cook_WriteLevel(path.c_str(), 2, 3, components, 2, nullptr) == 0 && !LastError().empty());

    const std::vector<u32> past = { 3 };
    const CookLevelComponent misplaced[] = { { HashName("tag"), 0, 1, past.data(), nullptr } };
    assert(Cook_WriteLevel(path.c_str(), 64, 3, misplaced, 1, nullptr) == 0 && !LastError().empty());
}

static void TestQuaternion()
{
    const double none[3] = { 0, 0, 0 };
    float quaternion[4] = {};
    Cook_QuaternionFromEuler(none, quaternion);
    assert(quaternion[0] == 1 && quaternion[1] == 0 && quaternion[2] == 0 && quaternion[3] == 0);

    const double euler[3] = { 0.3, -1.2, 2.5 };
    const Math::Quaternion<double> expected = Math::Quaternion<double>::FromEulerAngles(Math::Vector<double, 3>(euler[0], euler[1], euler[2]));
    Cook_QuaternionFromEuler(euler, quaternion);

    for (u32 index = 0; index < 4; ++index)
    {
        assert(quaternion[index] == static_cast<float>(expected.Data[index]));
    }

    assert(quaternion[0] != quaternion[1] && quaternion[1] != quaternion[2] && quaternion[2] != quaternion[3]);
}

static void TestAssetVersions()
{
    assert(Cook_GetAssetVersion("Mesh") == Mesh::AssetVersion);
    assert(Cook_GetAssetVersion("Bitmap") == Bitmap::AssetVersion);
    assert(Cook_GetAssetVersion("Material") == Material::AssetVersion);
    assert(Cook_GetAssetVersion("Font") == Font::AssetVersion);
    assert(Cook_GetAssetVersion("Level") == Level::AssetVersion);
    assert(Cook_GetAssetVersion("Script") == Script::AssetVersion);
    assert(Cook_GetAssetVersion("Shader") == Shader::AssetVersion);
    assert(Cook_GetAssetVersion("Nothing") == 0);
    assert(Cook_HashName("Models/Cube.model") == HashName("Models/Cube.model"));
}

static void TestValidation()
{
    const std::string path = Path("Invalid/Invalid.asset");

    const std::vector<u8> texels = { 1, 2, 3, 4 };
    CookBitmap bitmap = { 1, 1, 0, 1, texels.data(), texels.size() };
    bitmap.format = 3;
    assert(Cook_WriteBitmap(path.c_str(), &bitmap, nullptr) == 0 && !LastError().empty());
    bitmap.format = 0;
    bitmap.texel_size = 0;
    assert(Cook_WriteBitmap(path.c_str(), &bitmap, nullptr) == 0 && !LastError().empty());

    CookMaterial material = {};
    material.base_color_map.uv_set = 2;
    assert(Cook_WriteMaterial(path.c_str(), &material, nullptr) == 0 && !LastError().empty());
    material.base_color_map.uv_set = 0;
    material.emissive_map.color_space = 2;
    assert(Cook_WriteMaterial(path.c_str(), &material, nullptr) == 0 && !LastError().empty());

    const QuadData quad;

    CookMesh mesh = quad.Describe();
    mesh.vertex_count = 0;
    assert(Cook_WriteMesh(path.c_str(), &mesh, nullptr) == 0 && !LastError().empty());

    mesh = quad.Describe();
    mesh.index_count = 5;
    assert(Cook_WriteMesh(path.c_str(), &mesh, nullptr) == 0 && !LastError().empty());

    QuadData bad_index;
    bad_index.indices[4] = 4;
    mesh = bad_index.Describe();
    assert(Cook_WriteMesh(path.c_str(), &mesh, nullptr) == 0 && !LastError().empty());

    QuadData bad_range;
    bad_range.submeshes[1].index_count = 4;
    mesh = bad_range.Describe();
    assert(Cook_WriteMesh(path.c_str(), &mesh, nullptr) == 0 && !LastError().empty());

    mesh = quad.Describe();
    mesh.index_count = 0;
    assert(Cook_WriteMesh(path.c_str(), &mesh, nullptr) == 0 && !LastError().empty());

    QuadData empty_range;
    empty_range.submeshes[1].index_count = 0;
    mesh = empty_range.Describe();
    assert(Cook_WriteMesh(path.c_str(), &mesh, nullptr) == 0 && !LastError().empty());

    QuadData bad_slot;
    bad_slot.submeshes[0].material_slot = 2;
    mesh = bad_slot.Describe();
    assert(Cook_WriteMesh(path.c_str(), &mesh, nullptr) == 0 && !LastError().empty());

    std::vector<CookFontGlyph> glyphs(94);
    CookFont font = {};
    font.glyphs = glyphs.data();
    font.glyph_count = 94;
    assert(Cook_WriteFont(path.c_str(), &font, nullptr) == 0 && !LastError().empty());

    const std::vector<u8> bytecode = { 3, 2, 35, 7 };
    CookShader shader = { 3, 0, bytecode.data(), bytecode.size() };
    assert(Cook_WriteShader(path.c_str(), &shader, nullptr) == 0 && !LastError().empty());
    shader.stage = 0;
    shader.format = 2;
    assert(Cook_WriteShader(path.c_str(), &shader, nullptr) == 0 && !LastError().empty());
    shader.format = 0;
    shader.bytecode_size = 0;
    assert(Cook_WriteShader(path.c_str(), &shader, nullptr) == 0 && !LastError().empty());

    assert(!std::filesystem::exists(path));
}

static void WriteMaterial(const std::string& path, const std::vector<u64>& dependencies, const std::vector<u64>& streamed)
{
    const CookMaterial material = {};
    const CookLinks links = MakeLinks(dependencies, streamed);

    assert(Cook_WriteMaterial(path.c_str(), &material, &links) != 0);
}

static void TestRegistry()
{
    const std::string directory = Path("Registry");
    const std::string manifest = directory + "/Assets.manifest";

    const std::vector<u8> texels = { 1, 2, 3, 4 };
    const CookBitmap bitmap = { 1, 1, 0, 1, texels.data(), texels.size() };
    assert(Cook_WriteBitmap((directory + "/Textures/A.bitmap").c_str(), &bitmap, nullptr) == 1);

    const u64 bitmap_id = HashName("Textures/A.bitmap");
    const u64 material_id = HashName("Materials/M.material");
    WriteMaterial(directory + "/Materials/M.material", {}, { bitmap_id });

    const QuadData quad;
    const CookMesh mesh = quad.Describe();
    const std::vector<u64> mesh_dependencies = { material_id };
    const CookLinks mesh_links = MakeLinks(mesh_dependencies, {});
    assert(Cook_WriteMesh((directory + "/Models/Q.model").c_str(), &mesh, &mesh_links) == 1);

    const char* const paths[] = { "Models/Q.model", "Textures/A.bitmap", "Materials/M.material" };
    assert(Cook_WriteRegistry(directory.c_str(), paths, 3) == 1);
    assert(Cook_WriteRegistry(directory.c_str(), paths, 3) == 2);

    const std::vector<u8> data = ReadAll(manifest);
    AssetRegistry registry;
    MemoryReader reader(data);
    reader << registry;
    assert(!reader.IsError());
    assert(registry.records.size() == 3);

    const char* const sorted[] = { "Materials/M.material", "Models/Q.model", "Textures/A.bitmap" };
    const u32 types[] = { Material::AssetMagic, Mesh::AssetMagic, Bitmap::AssetMagic };

    for (u32 index = 0; index < 3; ++index)
    {
        const AssetRecord& record = registry.records[index];
        const std::vector<u8> file = ReadAll(directory + "/" + sorted[index]);

        assert(record.path == sorted[index]);
        assert(record.id == HashName(sorted[index]));
        assert(record.type == types[index]);
        assert(record.size == file.size());
        assert(record.content_hash == HashBytes(file));
    }

    assert(registry.records[0].dependencies.empty() && registry.records[0].streamed_dependencies == std::vector<u64>{ bitmap_id });
    assert(registry.records[1].dependencies == std::vector<u64>{ material_id } && registry.records[1].streamed_dependencies.empty());
    assert(registry.records[2].dependencies.empty() && registry.records[2].streamed_dependencies.empty());

    const std::string missing_directory = Path("RegistryMissing");
    WriteMaterial(missing_directory + "/Bad/Missing.material", { 0xDEAD }, {});
    const char* const missing_paths[] = { "Bad/Missing.material" };
    assert(Cook_WriteRegistry(missing_directory.c_str(), missing_paths, 1) == 0);
    assert(LastError() == "Bad/Missing.material depends on 000000000000dead, which was not cooked");
    assert(!std::filesystem::exists(missing_directory + "/Assets.manifest"));

    const std::string cycle_directory = Path("RegistryCycle");
    WriteMaterial(cycle_directory + "/A.material", { HashName("B.material") }, {});
    WriteMaterial(cycle_directory + "/B.material", {}, { HashName("A.material") });
    const char* const cycle_paths[] = { "B.material", "A.material" };
    assert(Cook_WriteRegistry(cycle_directory.c_str(), cycle_paths, 2) == 0);
    assert(LastError() == "A.material depends on itself");
    assert(!std::filesystem::exists(cycle_directory + "/Assets.manifest"));
}

static void TestKernels()
{
    const double positions[] = { 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0 };
    const double normals[] = { 0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1 };
    const double uvs[] = { 0, 0, 1, 0, 1, 1, 0, 1 };
    const uint32_t indices[] = { 0, 1, 2, 0, 2, 3 };
    double tangents[16] = {};

    Cook_GenerateTangents(positions, normals, uvs, 4, indices, 6, tangents);

    for (u32 vertex = 0; vertex < 4; ++vertex)
    {
        assert(tangents[vertex * 4] == 1.0 && tangents[vertex * 4 + 1] == 0.0 && tangents[vertex * 4 + 2] == 0.0 && tangents[vertex * 4 + 3] == 1.0);
    }

    uint8_t pixels[16] = { 10, 20, 30, 255, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    Cook_BleedTransparentColor(pixels, 2, 2, 32);

    for (u32 texel = 0; texel < 4; ++texel)
    {
        assert(pixels[texel * 4] == 10 && pixels[texel * 4 + 1] == 20 && pixels[texel * 4 + 2] == 30);
    }

    assert(pixels[3] == 255 && pixels[7] == 0 && pixels[11] == 0 && pixels[15] == 0);

    uint8_t opaque[8] = { 1, 2, 3, 255, 4, 5, 6, 255 };
    Cook_BleedTransparentColor(opaque, 2, 1, 32);
    assert(opaque[0] == 1 && opaque[4] == 4);

    const double colors[] = { 1, 1, 1, 0, 0, 0 };
    uint32_t packed[2] = {};
    Cook_EncodeColors(colors, 3, 2, packed);
    assert(packed[0] == 0xFFFFFFFFu && packed[1] == 0xFF000000u);

    const double translucent[] = { 0, 0, 0, 0.5 };
    Cook_EncodeColors(translucent, 4, 1, packed);
    assert(packed[0] == 0x80000000u);
}

static void TestSaveFileAtomic()
{
    const std::filesystem::path path = Directory / "Atomic/File.bin";
    const std::vector<u8> first = { 1, 2, 3 };
    const std::vector<u8> second = { 1, 2, 4 };

    assert(SaveFileAtomic(path, first) == SaveResult::Written);
    assert(SaveFileAtomic(path, first) == SaveResult::Unchanged);
    assert(SaveFileAtomic(path, second) == SaveResult::Written);
    assert(SaveFileAtomic(path, second) == SaveResult::Unchanged);
    assert(LoadFile(path.string().c_str()) == second);
    assert(!std::filesystem::exists(path.string() + ".tmp"));
}

static void TestCookProtocol()
{
    CookEvent started;
    started.type = CookEventType::TaskStarted;
    started.source = "Images/UV.png";

    CookEvent diagnostic;
    diagnostic.type = CookEventType::Diagnostic;
    diagnostic.severity = Log::Level::Error;
    diagnostic.line = 12;
    diagnostic.column = 5;
    diagnostic.source = "Levels/Test.level.json";
    diagnostic.code = "CK1001";
    diagnostic.message = "Models/Missing.model is not cooked by any source";

    CookEvent finished;
    finished.type = CookEventType::TaskFinished;
    finished.failed = true;
    finished.duration = 0.5f;
    finished.source = "Images/UV.png";
    finished.detail = "source changed";

    std::vector<u8> stream;
    AppendCookEvent(stream, started);
    AppendCookEvent(stream, diagnostic);
    AppendCookEvent(stream, finished);

    std::vector<u8> cut(stream.begin(), stream.end() - 1);
    CookEvent taken;

    assert(TakeCookEvent(stream, taken));
    assert(taken.type == CookEventType::TaskStarted && taken.source == "Images/UV.png");

    assert(TakeCookEvent(stream, taken));
    assert(taken.type == CookEventType::Diagnostic && taken.severity == Log::Level::Error);
    assert(taken.line == 12 && taken.column == 5 && taken.code == "CK1001");
    assert(taken.source == diagnostic.source && taken.message == diagnostic.message);

    assert(TakeCookEvent(stream, taken));
    assert(taken.type == CookEventType::TaskFinished && taken.failed && taken.duration == 0.5f && taken.detail == "source changed");

    assert(stream.empty() && !TakeCookEvent(stream, taken));

    assert(TakeCookEvent(cut, taken) && TakeCookEvent(cut, taken));
    assert(!TakeCookEvent(cut, taken) && !cut.empty());
}

static std::string PollUntil(void* watch, const char* line)
{
    std::string lines;

    for (u32 attempt = 0; attempt < 250 && lines.find(line) == std::string::npos; ++attempt)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        lines += Cook_PollWatch(watch);
    }

    return lines;
}

static void TestWatch()
{
    const std::filesystem::path directory = Directory / "Watched";
    std::filesystem::create_directories(directory / "Sub");

    void* watch = Cook_BeginWatch(directory.string().c_str());
    assert(std::string(Cook_PollWatch(watch)).empty());

    SaveFile((directory / "Sub/File.txt").string().c_str(), std::vector<u8>{ 1, 2, 3 });
    assert(PollUntil(watch, "+Sub/File.txt\n").find("+Sub/File.txt\n") != std::string::npos);

    std::filesystem::remove(directory / "Sub/File.txt");
    assert(PollUntil(watch, "-Sub/File.txt\n").find("-Sub/File.txt\n") != std::string::npos);

    Cook_EndWatch(watch);
}

int main()
{
    std::filesystem::remove_all(Directory);

    TestBitmap();
    TestMaterial();
    TestMesh();
    TestFont();
    TestScript();
    TestShader();
    TestAssetVersions();
    TestValidation();
    TestRegistry();
    TestKernels();
    TestSaveFileAtomic();
    TestSchema();
    TestLevel();
    TestQuaternion();
    TestCookProtocol();
    TestWatch();

    std::filesystem::remove_all(Directory);

    return 0;
}
