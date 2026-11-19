// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <algorithm>
#include <assert.h>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#define ASSET_COMPILER_API
extern "C"
{
#include <AssetCompiler.h>
}

#include <Archive.h>
#include <AssetTypes.h>
#include <AudioTypes.h>
#include <ECSTypes.h>
#include <ECSUtils.h>
#include <GraphicsTypes.h>
#include <Hash.h>
#include <Utils/File.h>
#include <VMTypes.h>

static const std::filesystem::path Directory(ASSET_COMPILER_TEST_DIRECTORY);

static std::string PathOf(const char* name)
{
    return (Directory / name).string();
}

// Reads a written asset back the way the runtime does, and returns its bulk section.
template<typename T>
static std::vector<u8> ReadAsset(const char* name, AssetHeader& header, T& asset)
{
    std::vector<u8> data;
    assert(TryLoadFile(PathOf(name), data));

    MemoryReader reader(data);
    reader << header;
    SerializeAssetPayload(reader, asset);
    assert(!reader.IsError() && header.magic == T::AssetMagic && header.version == T::AssetVersion);

    return { data.end() - static_cast<std::ptrdiff_t>(header.bulk_size), data.end() };
}

static void TestWriters()
{
    const uint64_t dependencies[] = { 11 };
    const uint64_t streamed[] = { 22, 33 };
    const AssetCompilerLinks links = { dependencies, 1, streamed, 2 };
    AssetHeader header;

    const uint8_t texels[] = { 1, 2, 3, 4 };
    const AssetCompilerBitmap bitmap = { 1, 1, static_cast<uint32_t>(BitmapFormat::RGBA8), 1, texels, sizeof(texels) };
    assert(AssetCompiler_WriteBitmap(PathOf("Bitmap.bitmap").c_str(), &bitmap, &links) == 1);
    assert(AssetCompiler_WriteBitmap(PathOf("Bitmap.bitmap").c_str(), &bitmap, &links) == 2);

    Bitmap read_bitmap;
    const std::vector<u8> bulk = ReadAsset("Bitmap.bitmap", header, read_bitmap);
    assert(header.dependencies == std::vector<AssetId>{ 11 } && header.streamed_dependencies == (std::vector<AssetId>{ 22, 33 }));
    assert(read_bitmap.width == 1 && read_bitmap.texels.size == sizeof(texels) && bulk == std::vector<u8>(texels, texels + 4));
    assert(read_bitmap.flags == BitmapFlags::None && read_bitmap.cpu_texels.empty());

    const AssetCompilerBitmap readable = { 1, 1, static_cast<uint32_t>(BitmapFormat::RGBA8), 1, texels, sizeof(texels), static_cast<uint32_t>(BitmapFlags::CpuReadable) };
    assert(AssetCompiler_WriteBitmap(PathOf("Readable.bitmap").c_str(), &readable, nullptr) == 1);

    Bitmap read_readable;
    ReadAsset("Readable.bitmap", header, read_readable);
    assert(HasBitmapFlags(read_readable.flags, BitmapFlags::CpuReadable) && read_readable.cpu_texels.empty());

    AssetCompilerMaterial material = {};
    material.metallic = 0.5f;
    material.maps[2] = { 77, 2.0f, 1, static_cast<uint8_t>(ColorSpace::Linear) };
    assert(AssetCompiler_WriteMaterial(PathOf("Material.material").c_str(), &material, nullptr) == 1);

    Material read_material;
    ReadAsset("Material.material", header, read_material);
    assert(read_material.parameters.metallic == 0.5f && read_material.normal_map.bitmap == 77 && read_material.normal_map.uv_set == 1);

    const float positions[] = { 0, 0, 0, 2, 0, 0, 0, 3, 0 };
    const float normals[] = { 0, 0, 1, 0, 0, 1, 0, 0, 1 };
    const float uvs[] = { 0, 0, 1, 0, 0, 1 };
    const float tangents[] = { 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1 };
    const uint32_t colors[] = { ~0u, ~0u, ~0u };
    const uint32_t indices[] = { 0, 1, 2 };
    const AssetCompilerSubmesh submeshes[] = { { 0, 3, 0 } };
    const AssetCompilerMaterialSlot slots[] = { { 5, 6 } };
    const AssetCompilerMesh mesh = { 3, positions, normals, colors, uvs, uvs, tangents, 3, indices, 1, submeshes, 1, slots };
    assert(AssetCompiler_WriteMesh(PathOf("Mesh.model").c_str(), &mesh, nullptr) == 1);

    Mesh read_mesh;
    const std::vector<u8> geometry = ReadAsset("Mesh.model", header, read_mesh);
    assert(geometry.size() == 3 * sizeof(Vertex) + 3 * sizeof(u32) && read_mesh.aabb.max.x == 2.0f && read_mesh.aabb.max.y == 3.0f);
    assert(read_mesh.submeshes.size() == 1 && read_mesh.submeshes[0].aabb.max.x == 2.0f && read_mesh.material_slots[0].material == 6);

    std::vector<AssetCompilerGlyph> glyphs(FontGlyphCount);
    glyphs[1].unicode = 33;
    const AssetCompilerFont font = { 9, { 1, 2, 3, 4, 5, 6, 7, 8, 9 }, glyphs.data(), FontGlyphCount };
    assert(AssetCompiler_WriteFont(PathOf("Font.font").c_str(), &font, nullptr) == 1);

    Font read_font;
    ReadAsset("Font.font", header, read_font);
    assert(read_font.atlas == 9 && read_font.data.underline_thickness == 9.0f && read_font.glyphs[1].unicode == 33);

    const uint8_t bytecode[] = { 7, 8 };
    const AssetCompilerShader shader = { static_cast<uint32_t>(ShaderStage::Fragment), static_cast<uint32_t>(ShaderFormat::SPIRV), bytecode, 2 };
    assert(AssetCompiler_WriteShader(PathOf("Shader.shader").c_str(), &shader, nullptr) == 1);

    Shader read_shader;
    ReadAsset("Shader.shader", header, read_shader);
    assert(read_shader.stage == ShaderStage::Fragment && read_shader.bytecode == std::vector<u8>({ 7, 8 }));

    // 300 stereo frames are one QOA frame of 15 slices, after the state of each channel.
    std::vector<int16_t> samples(600);
    samples[1] = 1000;
    const AssetCompilerAudioClip clip = { 44100, 2, 300, static_cast<uint32_t>(AudioCompression::None), samples.data() };
    assert(AssetCompiler_WriteAudioClip(PathOf("Clip.audio").c_str(), &clip, nullptr) == 1);

    AudioClip read_clip;
    const std::vector<u8> pcm = ReadAsset("Clip.audio", header, read_clip);
    assert(read_clip.sample_rate == 44100 && read_clip.channel_count == 2 && read_clip.frame_count == 300 && read_clip.compression == AudioCompression::None);
    assert(read_clip.samples.size == 1200 && std::memcmp(pcm.data(), samples.data(), pcm.size()) == 0);

    const AssetCompilerAudioClip qoa = { 44100, 2, 300, static_cast<uint32_t>(AudioCompression::Qoa), samples.data() };
    assert(AssetCompiler_WriteAudioClip(PathOf("Qoa.audio").c_str(), &qoa, nullptr) == 1);

    ReadAsset("Qoa.audio", header, read_clip);
    assert(read_clip.compression == AudioCompression::Qoa && read_clip.samples.size == (16 + 15 * 8) * 2);

    assert(AssetCompiler_WriteScript(PathOf("Script.script").c_str(), "Scripts/A.lua", "return 1", 8, nullptr) == 1);

    Script read_script;
    ReadAsset("Script.script", header, read_script);
    assert(read_script.name == "Scripts/A.lua" && read_script.source == "return 1");

    const uint32_t actors[] = { 1 };
    const float value = 4.0f;
    const AssetCompilerLevelComponent component = { 123, sizeof(float), 1, actors, reinterpret_cast<const uint8_t*>(&value) };
    assert(AssetCompiler_WriteLevel(PathOf("Level.level").c_str(), 64, 2, &component, 1, nullptr) == 1);

    Level read_level;
    ReadAsset("Level.level", header, read_level);

    std::vector<u8> image;
    MemoryWriter writer(image);
    const ECS::ImageComponent image_component = { 123, sizeof(float), actors, std::as_bytes(std::span(&value, 1)) };
    assert(ECS::WriteImage(writer, 64, 2, { &image_component, 1 }) && read_level.image == image);
}

static void TestValidation()
{
    const std::string path = PathOf("Invalid.asset");

    const AssetCompilerBitmap bitmap = { 1, 1, 3, 1, nullptr, 0 };
    assert(AssetCompiler_WriteBitmap(path.c_str(), &bitmap, nullptr) == 0 && *AssetCompiler_GetLastError() != '\0');

    const int16_t samples[3] = {};
    const AssetCompilerAudioClip clip = { 48000, 3, 1, static_cast<uint32_t>(AudioCompression::None), samples };
    assert(AssetCompiler_WriteAudioClip(path.c_str(), &clip, nullptr) == 0 && *AssetCompiler_GetLastError() != '\0');

    const uint8_t texels[8] = {};
    const uint32_t rgba8 = static_cast<uint32_t>(BitmapFormat::RGBA8);
    const AssetCompilerBitmap unknown_flags = { 1, 1, rgba8, 1, texels, 4, 1u << 7 };
    assert(AssetCompiler_WriteBitmap(path.c_str(), &unknown_flags, nullptr) == 0);

    const AssetCompilerBitmap short_texels = { 2, 1, rgba8, 1, texels, 4, 0 };
    assert(AssetCompiler_WriteBitmap(path.c_str(), &short_texels, nullptr) == 0);

    const AssetCompilerBitmap no_mips = { 1, 1, rgba8, 0, texels, 4, 0 };
    assert(AssetCompiler_WriteBitmap(path.c_str(), &no_mips, nullptr) == 0);

    AssetCompilerMaterial material = {};
    material.maps[0].uv_set = 2;
    assert(AssetCompiler_WriteMaterial(path.c_str(), &material, nullptr) == 0);

    const float positions[] = { 0, 0, 0 };
    const uint32_t indices[] = { 0, 0, 1 };
    const AssetCompilerMesh mesh = { 1, positions, positions, nullptr, positions, positions, positions, 3, indices, 0, nullptr, 0, nullptr };
    assert(AssetCompiler_WriteMesh(path.c_str(), &mesh, nullptr) == 0);

    const AssetCompilerFont font = { 0, {}, nullptr, FontGlyphCount - 1 };
    assert(AssetCompiler_WriteFont(path.c_str(), &font, nullptr) == 0);

    const AssetCompilerShader shader = { 3, 0, nullptr, 0 };
    assert(AssetCompiler_WriteShader(path.c_str(), &shader, nullptr) == 0);

    assert(!std::filesystem::exists(path));
}

static void TestRegistry()
{
    const std::filesystem::path root = Directory / "Registry";
    const uint64_t b = HashName("B.script");
    const uint64_t a = HashName("A.script");
    const AssetCompilerLinks a_links = { &b, 1, nullptr, 0 };
    const AssetCompilerLinks b_links = { nullptr, 0, &a, 1 };

    assert(AssetCompiler_WriteScript((root / "A.script").string().c_str(), "A", "", 0, &a_links) == 1);
    assert(AssetCompiler_WriteScript((root / "B.script").string().c_str(), "B", "", 0, nullptr) == 1);

    const char* paths[] = { "B.script", "A.script" };
    assert(AssetCompiler_WriteRegistry(root.string().c_str(), paths, 2) == 1);

    std::vector<u8> data;
    assert(TryLoadFile(root / "Assets.manifest", data));

    AssetRegistry registry;
    MemoryReader reader(data);
    reader << registry;
    assert(!reader.IsError() && registry.records.size() == 2 && registry.records[0].path == "A.script" && registry.records[0].dependencies[0] == b);

    assert(AssetCompiler_WriteRegistry(root.string().c_str(), paths + 1, 1) == 0);
    assert(std::string(AssetCompiler_GetLastError()).find("was not cooked") != std::string::npos);

    assert(AssetCompiler_WriteScript((root / "B.script").string().c_str(), "B", "", 0, &b_links) == 1);
    assert(AssetCompiler_WriteRegistry(root.string().c_str(), paths, 2) == 0);
    assert(std::string(AssetCompiler_GetLastError()).find("depends on itself") != std::string::npos);
}

// Packs a cooked folder, and reads it back the way a Dist build does: a small file, one
// that compresses across several blocks and one of random bytes, whose blocks are stored
// as they are.
static void TestPackage()
{
    const std::filesystem::path root = Directory / "Package";
    const std::filesystem::path package = Directory / "Assets.pak";

    std::string text;
    std::string noise;

    while (text.size() < AssetPackageIndex::BlockSize * 3)
    {
        text += "return { value = " + std::to_string(text.size()) + " }\n";
    }

    for (u64 state = 1; noise.size() < AssetPackageIndex::BlockSize * 2 + 100;)
    {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        noise += static_cast<char>(state >> 56);
    }

    assert(AssetCompiler_WriteScript((root / "Game/A.script").string().c_str(), "Game/A.lua", "return 1", 8, nullptr) == 1);
    assert(AssetCompiler_WriteScript((root / "Game/Text.script").string().c_str(), "Game/Text.lua", text.c_str(), text.size(), nullptr) == 1);
    assert(AssetCompiler_WriteScript((root / "Rocket/Noise.script").string().c_str(), "Rocket/Noise.lua", noise.data(), noise.size(), nullptr) == 1);

    const char* paths[] = { "Game/A.script", "Game/Text.script", "Rocket/Noise.script" };
    assert(AssetCompiler_WriteRegistry(root.string().c_str(), paths, 3) == 1);
    assert(AssetCompiler_WritePackage(root.string().c_str(), package.string().c_str()) == 1);
    assert(AssetCompiler_WritePackage(root.string().c_str(), package.string().c_str()) == 2);

    PackageAssetSource source(package);
    AssetRegistry registry;
    assert(source.ReadRegistry(registry) && registry.records.size() == 3);

    u64 loose_size = 0;

    for (const AssetRecord& record : registry.records)
    {
        std::vector<u8> loose;
        assert(TryLoadFile(root / record.path, loose) && source.GetSize(record) == loose.size());
        loose_size += loose.size();

        // The whole file, a range from inside its first block, one across the edge of two
        // blocks and its last byte.
        const u64 edge = std::min<u64>(AssetPackageIndex::BlockSize - 3, loose.size() - 7);
        const std::pair<u64, u64> ranges[] = { { 0, loose.size() }, { 1, loose.size() - 1 }, { edge, 7 }, { loose.size() - 1, 1 } };

        for (const auto [offset, size] : ranges)
        {
            std::vector<u8> packed(size);
            assert(source.Read(record, offset, packed.data(), packed.size()));
            assert(std::equal(packed.begin(), packed.end(), loose.begin() + offset));
        }

        assert(!source.Read(record, loose.size(), loose.data(), 1));
    }

    assert(std::filesystem::file_size(package) < loose_size);

    // A package cut short does not hold the blocks its index lists.
    std::filesystem::resize_file(package, std::filesystem::file_size(package) - 1);
    assert(!PackageAssetSource(package).ReadRegistry(registry));

    // A file cooked again after the manifest is not packed as it was listed.
    assert(AssetCompiler_WriteScript((root / "Game/A.script").string().c_str(), "Game/A.lua", "return 100", 10, nullptr) == 1);
    assert(AssetCompiler_WritePackage(root.string().c_str(), package.string().c_str()) == 0);
}

static void TestSchema()
{
    Schema schema;
    schema.max_actors = 64;
    schema.components.push_back({ "light", 9, 8, 16, { 1, 2, 3, 4, 5, 6, 7, 8 }, { { "type", "uint8_t", 0, { "directional", "point" } } } });

    std::vector<u8> data;
    MemoryWriter writer(data);
    writer << schema;
    assert(SaveFileAtomic(Directory / "Components.schema", data) == SaveResult::Written);

    uint32_t max_actors = 0;
    void* native = AssetCompiler_ReadSchema(PathOf("Components.schema").c_str(), &max_actors);
    assert(native != nullptr && max_actors == 64);

    AssetCompilerComponent component;
    AssetCompilerField field;
    assert(AssetCompiler_GetComponent(native, 0, &component) && std::string(component.name) == "light" && component.stride == 8 && component.initial[7] == 8);
    assert(!AssetCompiler_GetComponent(native, 1, &component));
    assert(AssetCompiler_GetField(native, 0, 0, &field) && std::string(field.type) == "uint8_t");
    assert(!AssetCompiler_GetField(native, 0, 1, &field));
    assert(std::string(AssetCompiler_GetEnumerator(native, 0, 0, 1)) == "point" && AssetCompiler_GetEnumerator(native, 0, 0, 2) == nullptr);

    AssetCompiler_FreeSchema(native);
    assert(AssetCompiler_ReadSchema(PathOf("Missing.schema").c_str(), &max_actors) == nullptr);
}

static void TestBitmapMips()
{
    Bitmap rgba8;
    rgba8.width = 4;
    rgba8.height = 2;
    rgba8.format = BitmapFormat::RGBA8;
    rgba8.mip_count = 3;
    assert(GetBitmapMipSize(rgba8, 0) == 32 && GetBitmapMipSize(rgba8, 1) == 8 && GetBitmapMipSize(rgba8, 2) == 4);
    assert(GetBitmapMipOffset(rgba8, 0) == 0 && GetBitmapMipOffset(rgba8, 2) == 40 && GetBitmapMipOffset(rgba8, 3) == 44);

    Bitmap bc7;
    bc7.width = 5;
    bc7.height = 3;
    bc7.format = BitmapFormat::BC7;
    bc7.mip_count = 3;
    assert(GetBitmapMipSize(bc7, 0) == 32 && GetBitmapMipSize(bc7, 1) == 16 && GetBitmapMipSize(bc7, 2) == 16);
    assert(GetBitmapMipOffset(bc7, 3) == 64);

    assert(GetBitmapMipTexels(rgba8, 1).empty());

    rgba8.cpu_texels.resize(44);
    rgba8.cpu_texels[40] = 7;
    const std::span<const u8> smallest = GetBitmapMipTexels(rgba8, 2);
    assert(smallest.size() == 4 && smallest[0] == 7 && GetBitmapMipTexels(rgba8, 3).empty());

    rgba8.cpu_texels.resize(43);
    assert(GetBitmapMipTexels(rgba8, 2).empty());
}

int main()
{
    std::filesystem::remove_all(Directory);

    TestBitmapMips();
    TestWriters();
    TestValidation();
    TestRegistry();
    TestPackage();
    TestSchema();

    std::filesystem::remove_all(Directory);

    return 0;
}
