// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <algorithm>
#include <array>
#include <assert.h>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <Archive.h>
#include <AssetCompiler.h>
#include <AssetTypes.h>
#include <AudioTypes.h>
#include <ECSTypes.h>
#include <ECSUtils.h>
#include <GraphicsTypes.h>
#include <RenderingTypes.h>
#include <Hash.h>
#include <Utils/File.h>
#include <VMTypes.h>

using namespace AssetCompiler;

static const std::filesystem::path Directory(ASSET_COMPILER_TEST_DIRECTORY);

static std::filesystem::path PathOf(const char* name)
{
    return Directory / name;
}

static std::vector<u8> Bytes(std::string_view text)
{
    return { text.begin(), text.end() };
}

static void WriteText(const std::filesystem::path& path, std::string_view text)
{
    assert(SaveFileAtomic(path, Bytes(text)) != SaveResult::Failed);
}

// Reads a written asset back the way the runtime does, and returns its bulk section.
template<typename T>
static std::vector<u8> ReadAsset(const std::filesystem::path& path, AssetHeader& header, T& asset)
{
    std::vector<u8> data;
    assert(TryLoadFile(path, data));

    MemoryReader reader(data);
    reader << header;
    SerializeAssetPayload(reader, asset);
    assert(!reader.IsError() && header.magic == T::AssetMagic && header.version == T::AssetVersion);

    return { data.end() - static_cast<std::ptrdiff_t>(header.bulk_size), data.end() };
}

template<typename T>
static std::vector<u8> ReadAsset(const char* name, AssetHeader& header, T& asset)
{
    return ReadAsset(PathOf(name), header, asset);
}

static Bitmap MakeBitmap(u32 width, u32 height, u32 mip_count, BitmapFormat format = BitmapFormat::RGBA8, BitmapFlags flags = BitmapFlags::None)
{
    Bitmap bitmap;
    bitmap.width = width;
    bitmap.height = height;
    bitmap.format = format;
    bitmap.mip_count = mip_count;
    bitmap.flags = flags;

    return bitmap;
}

static Material MakeMaterial()
{
    Material material;
    std::memset(&material, 0, sizeof(material));

    return material;
}

static void TestWriters()
{
    const Links links = { { 11 }, { 22, 33 } };
    AssetHeader header;
    std::string error;

    const u8 texels[] = { 1, 2, 3, 4 };
    Bitmap bitmap = MakeBitmap(1, 1, 1);
    assert(WriteBitmap(PathOf("Bitmap.bitmap"), bitmap, texels, links, error) == SaveResult::Written);
    assert(WriteBitmap(PathOf("Bitmap.bitmap"), bitmap, texels, links, error) == SaveResult::Unchanged);

    Bitmap read_bitmap;
    const std::vector<u8> bulk = ReadAsset("Bitmap.bitmap", header, read_bitmap);
    assert(header.dependencies == std::vector<AssetId>{ 11 } && header.streamed_dependencies == (std::vector<AssetId>{ 22, 33 }));
    assert(read_bitmap.width == 1 && read_bitmap.texels.size == sizeof(texels) && bulk == std::vector<u8>(texels, texels + 4));
    assert(read_bitmap.flags == BitmapFlags::None && read_bitmap.cpu_texels.empty());

    Bitmap readable = MakeBitmap(1, 1, 1, BitmapFormat::RGBA8, BitmapFlags::CpuReadable);
    assert(WriteBitmap(PathOf("Readable.bitmap"), readable, texels, {}, error) == SaveResult::Written);

    Bitmap read_readable;
    ReadAsset("Readable.bitmap", header, read_readable);
    assert(HasBitmapFlags(read_readable.flags, BitmapFlags::CpuReadable) && read_readable.cpu_texels.empty());

    Material material = MakeMaterial();
    material.parameters.metallic = 0.5f;
    material.normal_map = { 77, 2.0f, 1, ColorSpace::Linear };
    assert(WriteMaterial(PathOf("Material.material"), material, {}, error) == SaveResult::Written);

    Material read_material;
    ReadAsset("Material.material", header, read_material);
    assert(read_material.parameters.metallic == 0.5f && read_material.normal_map.bitmap == 77 && read_material.normal_map.uv_set == 1);

    MeshDesc mesh;
    const float positions[] = { 0, 0, 0, 2, 0, 0, 0, 3, 0 };

    for (u32 vertex = 0; vertex < 3; ++vertex)
    {
        Vertex& target = mesh.vertices.emplace_back();
        target.position = Vector3(positions[vertex * 3], positions[vertex * 3 + 1], positions[vertex * 3 + 2]);
        target.normal = Vector3(0.0f, 0.0f, 1.0f);
        target.color.data = ~0u;
        target.uv0 = Vector2(0.0f, 0.0f);
        target.uv1 = Vector2(0.0f, 0.0f);
        target.tangent = Vector4(1.0f, 0.0f, 0.0f, 1.0f);
    }

    mesh.indices = { 0, 1, 2 };
    mesh.submeshes = { { 0, 3, {}, 0 } };
    mesh.material_slots = { { 5, 6 } };
    assert(WriteMesh(PathOf("Mesh.model"), mesh, {}, error) == SaveResult::Written);

    Mesh read_mesh;
    const std::vector<u8> geometry = ReadAsset("Mesh.model", header, read_mesh);
    assert(geometry.size() == 3 * sizeof(Vertex) + 3 * sizeof(u32) && read_mesh.aabb.max.x == 2.0f && read_mesh.aabb.max.y == 3.0f);
    assert(read_mesh.submeshes.size() == 1 && read_mesh.submeshes[0].aabb.max.x == 2.0f && read_mesh.material_slots[0].material == 6);

    Font font;
    std::memset(&font, 0, sizeof(font));
    font.atlas = 9;
    font.data.underline_thickness = 9.0f;
    font.glyphs[1].unicode = 33;
    assert(WriteFont(PathOf("Font.font"), font, {}, error) == SaveResult::Written);

    Font read_font;
    ReadAsset("Font.font", header, read_font);
    assert(read_font.atlas == 9 && read_font.data.underline_thickness == 9.0f && read_font.glyphs[1].unicode == 33);

    Shader shader;
    shader.stage = ShaderStage::Fragment;
    shader.format = ShaderFormat::SPIRV;
    shader.bytecode = { 7, 8 };
    assert(WriteShader(PathOf("Shader.shader"), shader, {}, error) == SaveResult::Written);

    Shader read_shader;
    ReadAsset("Shader.shader", header, read_shader);
    assert(read_shader.stage == ShaderStage::Fragment && read_shader.bytecode == std::vector<u8>({ 7, 8 }));

    // 300 stereo frames are one QOA frame of 15 slices, after the state of each channel.
    AudioClipDesc clip = { 44100, 2, AudioCompression::None, std::vector<i16>(600) };
    clip.samples[1] = 1000;
    assert(WriteAudioClip(PathOf("Clip.audio"), clip, {}, error) == SaveResult::Written);

    AudioClip read_clip;
    const std::vector<u8> pcm = ReadAsset("Clip.audio", header, read_clip);
    assert(read_clip.sample_rate == 44100 && read_clip.channel_count == 2 && read_clip.frame_count == 300 && read_clip.compression == AudioCompression::None);
    assert(read_clip.samples.size == 1200 && std::memcmp(pcm.data(), clip.samples.data(), pcm.size()) == 0);

    clip.compression = AudioCompression::Qoa;
    assert(WriteAudioClip(PathOf("Qoa.audio"), clip, {}, error) == SaveResult::Written);

    ReadAsset("Qoa.audio", header, read_clip);
    assert(read_clip.compression == AudioCompression::Qoa && read_clip.samples.size == (16 + 15 * 8) * 2);

    Script script{ "Scripts/A.lua", "return 1" };
    assert(WriteScript(PathOf("Script.script"), script, {}, error) == SaveResult::Written);

    Script read_script;
    ReadAsset("Script.script", header, read_script);
    assert(read_script.name == "Scripts/A.lua" && read_script.source == "return 1");

    const ActorID actors[] = { 1 };
    const float value = 4.0f;
    const ECS::ImageComponent component = { 123, sizeof(float), actors, std::as_bytes(std::span(&value, 1)) };
    assert(WriteLevel(PathOf("Level.level"), 64, 2, { &component, 1 }, {}, error) == SaveResult::Written);

    Level read_level;
    ReadAsset("Level.level", header, read_level);

    std::vector<u8> image;
    MemoryWriter writer(image);
    assert(ECS::WriteImage(writer, 64, 2, { &component, 1 }) && read_level.image == image);
}

static void TestValidation()
{
    const std::filesystem::path path = PathOf("Invalid.asset");
    std::string error;

    Bitmap unknown_format = MakeBitmap(1, 1, 1, static_cast<BitmapFormat>(3));
    assert(WriteBitmap(path, unknown_format, {}, {}, error) == SaveResult::Failed && !error.empty());

    const AudioClipDesc clip = { 48000, 3, AudioCompression::None, std::vector<i16>(3) };
    error.clear();
    assert(WriteAudioClip(path, clip, {}, error) == SaveResult::Failed && !error.empty());

    const u8 texels[8] = {};
    Bitmap unknown_flags = MakeBitmap(1, 1, 1, BitmapFormat::RGBA8, static_cast<BitmapFlags>(1u << 7));
    assert(WriteBitmap(path, unknown_flags, { texels, 4 }, {}, error) == SaveResult::Failed);

    Bitmap short_texels = MakeBitmap(2, 1, 1);
    assert(WriteBitmap(path, short_texels, { texels, 4 }, {}, error) == SaveResult::Failed);

    Bitmap no_mips = MakeBitmap(1, 1, 0);
    assert(WriteBitmap(path, no_mips, { texels, 4 }, {}, error) == SaveResult::Failed);

    Material material = MakeMaterial();
    material.base_color_map.uv_set = 2;
    assert(WriteMaterial(path, material, {}, error) == SaveResult::Failed);

    MeshDesc mesh;
    mesh.vertices.resize(1);
    mesh.indices = { 0, 0, 1 };
    assert(WriteMesh(path, mesh, {}, error) == SaveResult::Failed);

    Shader shader;
    shader.stage = static_cast<ShaderStage>(3);
    assert(WriteShader(path, shader, {}, error) == SaveResult::Failed);

    assert(!std::filesystem::exists(path));
}

static void TestRegistry()
{
    const std::filesystem::path root = Directory / "Registry";
    const AssetId b = HashName("B.script");
    const AssetId a = HashName("A.script");
    std::string error;
    Script script_a{ "A", "" };
    Script script_b{ "B", "" };

    assert(WriteScript(root / "A.script", script_a, { { b }, {} }, error) == SaveResult::Written);
    assert(WriteScript(root / "B.script", script_b, {}, error) == SaveResult::Written);

    const std::string paths[] = { "B.script", "A.script" };
    assert(SaveRegistry(root, paths, error) == SaveResult::Written);

    std::vector<u8> data;
    assert(TryLoadFile(root / "Assets.manifest", data));

    AssetRegistry registry;
    MemoryReader reader(data);
    reader << registry;
    assert(!reader.IsError() && registry.records.size() == 2 && registry.records[0].path == "A.script" && registry.records[0].dependencies[0] == b);

    assert(SaveRegistry(root, std::span(paths).subspan(1), error) == SaveResult::Failed);
    assert(error.find("was not cooked") != std::string::npos);

    assert(WriteScript(root / "B.script", script_b, { {}, { a } }, error) == SaveResult::Written);
    assert(SaveRegistry(root, paths, error) == SaveResult::Failed);
    assert(error.find("depends on itself") != std::string::npos);
}

// Packs a cooked folder, and reads it back the way a Dist build does: a small file, one
// that compresses across several blocks and one of random bytes, whose blocks are stored
// as they are.
static void TestPackage()
{
    const std::filesystem::path root = Directory / "Package";
    const std::filesystem::path package = Directory / "Assets.pak";
    std::string error;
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

    Script brief{ "Game/A.lua", "return 1" };
    Script lengthy{ "Game/Text.lua", text };
    Script noisy{ "Rocket/Noise.lua", noise };
    assert(WriteScript(root / "Game/A.script", brief, {}, error) == SaveResult::Written);
    assert(WriteScript(root / "Game/Text.script", lengthy, {}, error) == SaveResult::Written);
    assert(WriteScript(root / "Rocket/Noise.script", noisy, {}, error) == SaveResult::Written);

    const std::string paths[] = { "Game/A.script", "Game/Text.script", "Rocket/Noise.script" };
    assert(SaveRegistry(root, paths, error) == SaveResult::Written);
    assert(SavePackage(root, package, error) == SaveResult::Written);
    assert(SavePackage(root, package, error) == SaveResult::Unchanged);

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
    brief.source = "return 100";
    assert(WriteScript(root / "Game/A.script", brief, {}, error) == SaveResult::Written);
    assert(SavePackage(root, package, error) == SaveResult::Failed);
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

    const Schema read = ReadSchema(PathOf("Components.schema"));
    assert(read.max_actors == 64 && read.components.size() == 1 && read.components[0].name == "light" && read.components[0].initial[7] == 8);
    assert(read.components[0].fields[0].type == "uint8_t" && read.components[0].fields[0].enumerators[1] == "point");

    bool failed = false;

    try
    {
        ReadSchema(PathOf("Missing.schema"));
    }
    catch (const CompilationError& error)
    {
        failed = error.diagnostics[0].code == "CK2001";
    }

    assert(failed);
}

static void TestBitmapMips()
{
    Bitmap rgba8 = MakeBitmap(4, 2, 3);
    assert(GetBitmapMipSize(rgba8, 0) == 32 && GetBitmapMipSize(rgba8, 1) == 8 && GetBitmapMipSize(rgba8, 2) == 4);
    assert(GetBitmapMipOffset(rgba8, 0) == 0 && GetBitmapMipOffset(rgba8, 2) == 40 && GetBitmapMipOffset(rgba8, 3) == 44);

    Bitmap bc7 = MakeBitmap(5, 3, 3, BitmapFormat::BC7);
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

// Runs the call and returns the code of the first diagnostic it fails with, or nothing.
template<typename Call>
static std::string FailureOf(Call&& call)
{
    try
    {
        call();
    }
    catch (const CompilationError& error)
    {
        return error.diagnostics[0].code;
    }

    return {};
}

static void TestJson()
{
    const JsonDocument document = ParseJson(Bytes("{\n  \"a\": [1, 2.5, true],\n  \"b\": {\"c\": null, \"d\": \"\\u00e9\\n\"}\n}"), "x.json");
    const JsonNode& a = *document.root.Find("a");

    assert(a.line == 2 && a.column == 8 && a.items.size() == 3);
    assert(a.items[0].type == JsonNode::Type::Integer && a.items[0].integer == 1 && a.items[1].number == 2.5 && a.items[2].boolean);
    assert(document.root.Find("b")->line == 3 && document.root.Find("b")->Find("c")->type == JsonNode::Type::Null);
    assert(document.root.Find("b")->Find("d")->string == "\xC3\xA9\n");

    try
    {
        ParseJson(Bytes("{\n  \"a\": 1,,\n}"), "x.json");
        assert(false);
    }
    catch (const CompilationError& error)
    {
        assert(error.diagnostics[0].code == "CK2001" && error.diagnostics[0].location->line == 2);
    }

    assert(FailureOf([] { ParseJson(Bytes("[1] 2"), "x.json"); }) == "CK2001");
    assert(FailureOf([] { ParseJson(Bytes("\"open"), "x.json"); }) == "CK2001");
}

static void TestExplain()
{
    const CacheKey key = { "s", { { "dep", "1" } }, "x", "C:1", { { "Script", "1" } }, {}, "T" };
    CacheKey dependency = key;
    dependency.dependencies["dep"] = "2";
    CacheKey settings = dependency;
    settings.source = "t";
    settings.settings = "y";

    assert(Explain(nullptr, key) == std::pair(Reason::New, std::string()));
    assert(!Explain(&key, key));
    assert(Explain(&key, dependency) == std::pair(Reason::DependencyChanged, std::string("dep")));
    assert(Explain(&key, settings)->first == Reason::SettingsChanged);
}

static void TestRules()
{
    const std::filesystem::path root = Directory / "Rules";
    WriteText(root / "AssetRules.json", R"({"rules": [{"match": "Images/**", "texture": {"mips": false}}, {"match": "Images/A.png", "texture": {"mips": true, "bleed": false}}]})");

    const Rules rules = LoadRules(root, { "texture" });
    std::string compression = "bc7";
    bool mips = true;
    bool bleed = true;
    const SettingField fields[] = { { "compression", &compression }, { "mips", &mips }, { "bleed", &bleed } };

    ResolveSettings(rules, "Images/A.png", "texture", fields);
    assert(mips && !bleed && compression == "bc7");

    mips = true;
    bleed = true;
    ResolveSettings(rules, "Images/Sub/B.png", "texture", fields);
    assert(!mips && bleed);

    assert(MatchGlob("Images", "Images/**") && MatchGlob("a/b/c.png", "**/*.png") && !MatchGlob("a/b.png", "*.png") && MatchGlob("A1.png", "A?.png"));

    WriteText(root / "AssetRules.json", R"({"rules": [{"match": "**", "texture": {"size": 1}}]})");
    assert(FailureOf([&] { ResolveSettings(LoadRules(root, { "texture" }), "A.png", "texture", fields); }) == "CK2003");

    WriteText(root / "AssetRules.json", R"({"rules": [{"match": "**", "texture": {"mips": "no"}}]})");
    assert(FailureOf([&] { ResolveSettings(LoadRules(root, { "texture" }), "A.png", "texture", fields); }) == "CK2003");

    WriteText(root / "AssetRules.json", R"({"rules": [{"match": "**", "sound": {}}]})");
    assert(FailureOf([&] { LoadRules(root, { "texture" }); }) == "CK2003");
}

static void AppendU32(std::vector<u8>& data, u32 value)
{
    for (u32 shift = 0; shift < 32; shift += 8)
    {
        data.push_back(static_cast<u8>(value >> shift));
    }
}

static void TestGlb()
{
    std::vector<u8> binary;

    for (const float value : { 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f })
    {
        u32 bits;
        std::memcpy(&bits, &value, 4);
        AppendU32(binary, bits);
    }

    binary.insert(binary.end(), { 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255 });

    std::string json = R"({"buffers": [{"byteLength": 48}], "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 36, "byteStride": 12}, {"buffer": 0, "byteOffset": 36, "byteLength": 12}],)"
                       R"( "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"}, {"bufferView": 1, "componentType": 5121, "count": 3, "type": "VEC4", "normalized": true}],)"
                       R"( "nodes": [{"translation": [1, 2, 3], "children": [1]}, {"scale": [2, 2, 2]}], "scenes": [{"nodes": [0]}]})";
    json.resize((json.size() + 3) / 4 * 4, ' ');

    std::vector<u8> data = Bytes("glTF");
    AppendU32(data, 2);
    AppendU32(data, static_cast<u32>(12 + 8 + json.size() + 8 + binary.size()));
    AppendU32(data, static_cast<u32>(json.size()));
    data.insert(data.end(), { 'J', 'S', 'O', 'N' });
    data.insert(data.end(), json.begin(), json.end());
    AppendU32(data, static_cast<u32>(binary.size()));
    data.insert(data.end(), { 'B', 'I', 'N', 0 });
    data.insert(data.end(), binary.begin(), binary.end());

    const Glb glb = ReadGlb(data, "x.glb");
    const GlbArray positions = ReadGlbAccessor(glb, 0);
    const GlbArray colors = ReadGlbAccessor(glb, 1);
    const std::vector<GlbSceneNode> nodes = GetGlbSceneNodes(glb);

    assert(positions.GetCount() == 3 && positions[1][0] == 1.0 && positions[1][1] == 0.0);
    assert(colors.width == 4 && colors[0][0] == 1.0 && colors[0][1] == 0.0 && colors[0][3] == 1.0);
    assert(nodes.size() == 2 && nodes[0].world[0][3] == 1.0 && nodes[1].world[0][3] == 1.0 && nodes[0].world[0][0] == 1.0 && nodes[1].world[0][0] == 2.0);

    assert(FailureOf([] { ReadGlb(Bytes("glTF"), "x.glb"); }) == "CK2001");
}

static void TestKernels()
{
    const std::array<double, 3> positions[] = { { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 } };
    const std::array<double, 3> normals[] = { { 0.0, 0.0, 1.0 }, { 0.0, 0.0, 1.0 }, { 0.0, 0.0, 1.0 } };
    const std::array<double, 2> uvs[] = { { 0.0, 0.0 }, { 1.0, 0.0 }, { 0.0, 1.0 } };
    const u32 indices[] = { 0, 1, 2 };

    assert((GenerateTangents(positions, normals, uvs, indices)[0] == std::array<double, 4>{ 1.0, 0.0, 0.0, 1.0 }));

    const double red[] = { 1.0, 0.0, 0.0, 1.0 };
    const double green[] = { 0.0, 1.0, 0.0, 0.0 };
    assert(EncodeColor(red, 4) == 0xFF0000FFu && EncodeColor(green, 4) == 0x0000FF00u && EncodeColor(red, 3) == 0xFF0000FFu);

    Image image{ 3, 1, { 10, 20, 30, 255, 0, 0, 0, 0, 0, 0, 0, 0 } };
    BleedImage(image);
    assert(image.pixels[4] == 10 && image.pixels[8] == 10 && image.pixels[7] == 0);
}

static u32 Crc32(std::span<const u8> data)
{
    u32 crc = ~0u;

    for (const u8 byte : data)
    {
        crc ^= byte;

        for (u32 bit = 0; bit < 8; ++bit)
        {
            crc = crc >> 1 ^ (0xEDB88320u & (0u - (crc & 1)));
        }
    }

    return ~crc;
}

static void AppendBigEndian(std::vector<u8>& data, u32 value)
{
    for (int shift = 24; shift >= 0; shift -= 8)
    {
        data.push_back(static_cast<u8>(value >> shift));
    }
}

// A PNG of RGBA pixels, its image data in one stored deflate block.
static std::vector<u8> MakePng(u32 width, u32 height, std::span<const u8> pixels)
{
    std::vector<u8> raw;

    for (u32 row = 0; row < height; ++row)
    {
        raw.push_back(0);
        raw.insert(raw.end(), pixels.begin() + row * width * 4, pixels.begin() + (row + 1) * width * 4);
    }

    u32 a = 1;
    u32 b = 0;

    for (const u8 byte : raw)
    {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }

    std::vector<u8> zlib = { 0x78, 0x01, 0x01, static_cast<u8>(raw.size()), static_cast<u8>(raw.size() >> 8), static_cast<u8>(~raw.size()), static_cast<u8>(~raw.size() >> 8) };
    zlib.insert(zlib.end(), raw.begin(), raw.end());
    AppendBigEndian(zlib, b << 16 | a);

    std::vector<u8> png = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    const auto chunk = [&](const char* type, const std::vector<u8>& body)
    {
        std::vector<u8> typed(type, type + 4);
        typed.insert(typed.end(), body.begin(), body.end());
        AppendBigEndian(png, static_cast<u32>(body.size()));
        png.insert(png.end(), typed.begin(), typed.end());
        AppendBigEndian(png, Crc32(typed));
    };

    std::vector<u8> header;
    AppendBigEndian(header, width);
    AppendBigEndian(header, height);
    header.insert(header.end(), { 8, 6, 0, 0, 0 });

    chunk("IHDR", header);
    chunk("IDAT", zlib);
    chunk("IEND", {});

    return png;
}

static std::vector<u8> MakeWav(u32 channel_count, u32 width, std::span<const u8> frames)
{
    std::vector<u8> wav = Bytes("RIFF");
    AppendU32(wav, static_cast<u32>(36 + frames.size()));
    wav.insert(wav.end(), { 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ' });
    AppendU32(wav, 16);
    wav.insert(wav.end(), { 1, 0, static_cast<u8>(channel_count), 0 });
    AppendU32(wav, 22050);
    AppendU32(wav, 22050 * channel_count * width);
    wav.insert(wav.end(), { static_cast<u8>(channel_count * width), 0, static_cast<u8>(width * 8), 0, 'd', 'a', 't', 'a' });
    AppendU32(wav, static_cast<u32>(frames.size()));
    wav.insert(wav.end(), frames.begin(), frames.end());

    return wav;
}

struct CookTest
{
    std::filesystem::path root = Directory / "Cook";
    std::filesystem::path game = root / "Game";
    CookSettings settings;

    CookTest()
    {
        std::filesystem::remove_all(root);

        settings.mounts = { { "Game", game } };
        settings.output = root / "Output";
        settings.cache = root / "Cache";
        settings.tools = std::filesystem::path(RK_PATH_BINARIES) / "ThirdParty";

        const u8 pixels[] = { 10, 20, 30, 255, 40, 50, 60, 255, 70, 80, 90, 255, 1, 2, 3, 255, 4, 5, 6, 255, 7, 8, 9, 255 };
        assert(SaveFileAtomic(game / "Image.png", MakePng(3, 2, pixels)) == SaveResult::Written);

        WriteText(game / "AssetRules.json", R"({"rules": [{"match": "**", "texture": {"compression": "none", "mips": false, "bleed": false}, "audio": {"compression": "none"}}]})");
        WriteText(game / "Alpha.lua", "return 1");
        WriteText(game / "Beta.material.json", R"({"metallic": 0, "base_color_map": {"bitmap": "Game/Image.bitmap", "color_space": "srgb"}})");
    }

    // The status of each source the cook compiled, or the failure when it failed.
    std::pair<bool, std::map<std::string, Status>> Cook()
    {
        const CookResult result = AssetCompiler::Cook(settings);
        std::map<std::string, Status> statuses;

        for (const TaskRecord& record : result.records)
        {
            statuses[record.source] = record.status;
        }

        return { result.succeeded, statuses };
    }
};

static void TestCookCompilesOnlyWhatChanged()
{
    CookTest test;

    auto [succeeded, statuses] = test.Cook();
    assert(succeeded && statuses.size() == 3 && std::ranges::all_of(statuses, [](const auto& entry) { return entry.second == Status::Compiled; }));
    assert(std::filesystem::is_regular_file(test.settings.output / "Assets.manifest"));

    std::tie(succeeded, statuses) = test.Cook();
    assert(succeeded && std::ranges::all_of(statuses, [](const auto& entry) { return entry.second == Status::UpToDate; }));

    // A setting set to what it was cooks the same bytes.
    WriteText(test.game / "AssetRules.json", R"({"rules": [{"match": "**", "texture": {"compression": "none", "mips": false, "bleed": false, "cpu_readable": false}, "audio": {"compression": "none"}}]})");
    std::tie(succeeded, statuses) = test.Cook();
    assert(succeeded && statuses["Game/Image.png"] == Status::Unchanged && statuses["Game/Alpha.lua"] == Status::UpToDate);

    WriteText(test.game / "Alpha.lua", "return 2");
    std::tie(succeeded, statuses) = test.Cook();
    assert(succeeded && statuses["Game/Alpha.lua"] == Status::Compiled);

    // The material reads its map, so it fails once the bitmap goes, and the bitmap is deleted.
    std::filesystem::remove(test.game / "Image.png");
    std::tie(succeeded, statuses) = test.Cook();
    assert(!succeeded && statuses["Game/Beta.material.json"] == Status::Failed);
    assert(!std::filesystem::exists(test.settings.output / "Game/Image.bitmap"));
}

static void TestPlanningErrorKeepsOutputs()
{
    CookTest test;
    assert(test.Cook().first);

    // Two sources cook to Game/Image.bitmap.
    WriteText(test.game / "Image.jpg", "");
    assert(!test.Cook().first);
    assert(std::filesystem::exists(test.settings.output / "Game/Image.bitmap"));
}

static void TestMountsReferenceEachOther()
{
    CookTest test;
    const std::filesystem::path rocket = test.root / "Rocket";
    WriteText(rocket / "Gamma.material.json", R"({"base_color_map": {"bitmap": "Game/Image.bitmap", "color_space": "linear"}})");
    test.settings.mounts.push_back({ "Rocket", rocket });

    assert(test.Cook().first);
    assert(std::filesystem::is_regular_file(test.settings.output / "Game/Beta.material") && std::filesystem::is_regular_file(test.settings.output / "Rocket/Gamma.material"));

    // A reference to what no source cooks fails.
    WriteText(rocket / "Gamma.material.json", R"({"base_color_map": {"bitmap": "Game/Missing.bitmap", "color_space": "linear"}})");
    assert(!test.Cook().first);
}

static void TestPackageIndexesTheManifestFirst()
{
    CookTest test;
    test.settings.package = test.root / "Assets.pak";
    assert(test.Cook().first);

    // The size of the index, its magic and version, then the manifest it holds.
    std::vector<u8> manifest;
    std::vector<u8> data;
    assert(TryLoadFile(test.settings.output / "Assets.manifest", manifest) && TryLoadFile(test.settings.package, data));

    u64 index_size = 0;
    u32 header[2] = {};
    std::memcpy(&index_size, data.data(), 8);
    std::memcpy(header, data.data() + 8, 8);
    assert(header[0] == 0x4B434150u && header[1] == 1);
    assert(std::equal(manifest.begin(), manifest.end(), data.begin() + 16) && data.size() > 8 + index_size);
}

static void TestTextureSettingsReachTheBitmap()
{
    CookTest test;
    WriteText(test.game / "AssetRules.json", R"({"rules": [{"match": "**", "texture": {"compression": "none", "mips": false, "bleed": false, "cpu_readable": true}}]})");
    assert(test.Cook().first);

    AssetHeader header;
    Bitmap bitmap;
    const std::vector<u8> texels = ReadAsset(test.settings.output / "Game/Image.bitmap", header, bitmap);
    assert(bitmap.width == 3 && bitmap.height == 2 && bitmap.format == BitmapFormat::RGBA8 && bitmap.mip_count == 1 && texels.size() == 24);
    assert(bitmap.flags == BitmapFlags::CpuReadable && texels[4] == 40 && texels[12] == 1);

    // An uncompressed texture cannot have mips.
    WriteText(test.game / "AssetRules.json", R"({"rules": [{"match": "**", "texture": {"compression": "none"}}]})");
    assert(!test.Cook().first);
}

static void TestAudioSamplesAre16Bit()
{
    CookTest test;
    const u8 stereo[] = { 1, 0, 0xFE, 0xFF, 3, 0, 0xFC, 0xFF };
    const u8 unsigned_bytes[] = { 0, 128, 255 };
    const u8 wide[] = { 0x99, 0x34, 0x12 };

    assert(SaveFileAtomic(test.game / "Stereo.wav", MakeWav(2, 2, stereo)) == SaveResult::Written);
    assert(SaveFileAtomic(test.game / "Byte.wav", MakeWav(1, 1, unsigned_bytes)) == SaveResult::Written);
    assert(SaveFileAtomic(test.game / "Wide.wav", MakeWav(1, 3, wide)) == SaveResult::Written);
    assert(test.Cook().first);

    const auto samples = [&](const char* name)
    {
        AssetHeader header;
        AudioClip clip;
        const std::vector<u8> bulk = ReadAsset(test.settings.output / "Game" / name, header, clip);
        std::vector<i16> values(bulk.size() / 2);
        std::memcpy(values.data(), bulk.data(), bulk.size());
        assert(clip.sample_rate == 22050 && clip.compression == AudioCompression::None);

        return values;
    };

    assert(samples("Stereo.audio") == (std::vector<i16>{ 1, -2, 3, -4 }));
    assert(samples("Byte.audio") == (std::vector<i16>{ -32768, 0, 32512 }));
    assert(samples("Wide.audio") == std::vector<i16>{ 0x1234 });

    // Three channels, and a compression there is none of, fail.
    const u8 three[6] = {};
    assert(SaveFileAtomic(test.game / "Three.wav", MakeWav(3, 2, three)) == SaveResult::Written);
    assert(!test.Cook().first);

    std::filesystem::remove(test.game / "Three.wav");
    WriteText(test.game / "AssetRules.json", R"({"rules": [{"match": "**", "texture": {"compression": "none", "mips": false, "bleed": false}, "audio": {"compression": "mp3"}}]})");
    assert(!test.Cook().first);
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
    TestJson();
    TestExplain();
    TestRules();
    TestGlb();
    TestKernels();
    TestCookCompilesOnlyWhatChanged();
    TestPlanningErrorKeepsOutputs();
    TestMountsReferenceEachOther();
    TestPackageIndexesTheManifestFirst();
    TestTextureSettingsReachTheBitmap();
    TestAudioSamplesAre16Bit();

    std::filesystem::remove_all(Directory);

    return 0;
}
