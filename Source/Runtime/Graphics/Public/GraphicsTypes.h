#pragma once

#include <algorithm>
#include <memory>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <Archive.h>
#include <BulkData.h>
#include <Common/RHI.h>
#include <Jobs/Task.h>
#include <CoreTypes.h>
#include <Color.h>
#include <Utils/BlockAllocator.h>

inline constexpr u32 InvalidResourceIndex = 0xFFFFFFFFu;
inline constexpr u32 MaxUserBufferEntries = 16;

inline constexpr RHI::GPUFormat BackBufferFormat = RHI::GPUFormat::BGRA8_SRGB;

struct TextureHandle
{
    u32 index = InvalidResourceIndex;

    bool IsValid() const
    {
        return index != InvalidResourceIndex;
    }

    bool operator==(const TextureHandle&) const = default;
};

struct BufferHandle
{
    u32 index = InvalidResourceIndex;

    bool IsValid() const
    {
        return index != InvalidResourceIndex;
    }

    bool operator==(const BufferHandle&) const = default;
};

enum class ResourceUsage : u8
{
    Read,
    Write,
    ReadWrite
};

struct TextureUse
{
    TextureHandle texture;
    RHI::GPUTextureLayout layout = RHI::GPUTextureLayout::Undefined;
    ResourceUsage usage = ResourceUsage::Read;
};

struct BufferUse
{
    BufferHandle buffer;
    RHI::GPUAccessType access = RHI::GPUAccessType::Undefined;
    ResourceUsage usage = ResourceUsage::Read;
};

struct PassInfo
{
    std::string_view name;
    bool side_effect = false;
};

struct ColorAttachment
{
    TextureHandle texture;

    RHI::GPULoadOp load_op = RHI::GPULoadOp::Load;
    RHI::GPUStoreOp store_op = RHI::GPUStoreOp::Store;
    RHI::GPUClearValue clear_value = RHI::GPUClearValue::Color();
};

struct DepthAttachment
{
    TextureHandle texture;

    RHI::GPULoadOp load_op = RHI::GPULoadOp::Load;
    RHI::GPUStoreOp store_op = RHI::GPUStoreOp::Store;
    RHI::GPUClearValue clear_value = RHI::GPUClearValue::Depth();
};

struct RenderPassDesc
{
    PassInfo info;

    ColorAttachment color_attachments[RHI::MAX_COLOR_ATTACHMENT_COUNT];
    u32 color_attachment_count = 0;

    DepthAttachment depth_attachment;

    std::span<const TextureUse> textures;
    std::span<const BufferUse> buffers;

    u32 width = 0;
    u32 height = 0;
};

struct PassDesc
{
    PassInfo info;

    std::span<const TextureUse> textures;
    std::span<const BufferUse> buffers;
};

// A CPU-side slice. The caller keeps its buffer and global slot live until all
// GPU work using it has finished.
struct BufferSlice
{
    const RHI::GPUBuffer* buffer = nullptr;
    u32 index = InvalidResourceIndex;
    u32 offset = 0;
};

// The push-constant payload: a native address on Vulkan, or a global storage
// buffer index and byte offset on D3D12. Encode once when building CPU data.
union ShaderBufferReference
{
    u64 address = 0;
    struct
    {
        u32 index;
        u32 offset;
    } descriptor;
};

static_assert(sizeof(ShaderBufferReference) == 8);

// The bindless texture and sampler indices carried in shader data. The resource
// owner keeps both descriptor slots live until their GPU consumers finish.
struct ShaderTextureReference
{
    u32 texture_index = InvalidResourceIndex;
    u32 sampler_index = InvalidResourceIndex;
};

static_assert(sizeof(ShaderTextureReference) == 8);

struct UserBuffer
{
    std::vector<ShaderBufferReference> references;

    bool IsEmpty() const
    {
        return references.empty();
    }

    std::span<const ShaderBufferReference> GetReferences() const
    {
        return references;
    }

    void Clear()
    {
        references.clear();
    }
};

struct DrawCommand
{
    const RHI::GPUGraphicsPipeline* pipeline = nullptr;

    u32 vertex_count = 0;
    u32 instance_count = 1;

    u32 first_vertex = 0;
    u32 first_instance = 0;

    // The part of the pass the draw may write: x, y, width and height in pixels
    // from the top left. A zero width leaves the whole pass.
    Vector4i scissor;

    // The 32 bit indices an indexed draw reads, in place of those of the geometry
    // pool. With it set and no indirect_buffer, the draw is one indexed draw of
    // index_count indices from first_index, with vertex_offset added to each, and
    // vertex_count and first_vertex are not used. An indirect draw reads its
    // indices from it too.
    const RHI::GPUBuffer* index_buffer = nullptr;
    u32 index_count = 0;
    u32 first_index = 0;
    i32 vertex_offset = 0;

    // When indirect_buffer is set the draw is a multi draw indirect count over the
    // geometry pool, or over index_buffer when that is set: up to max_draw_count
    // indexed draws are read from indirect_buffer, and the 32 bit draw count is read
    // from count_buffer.
    const RHI::GPUBuffer* indirect_buffer = nullptr;
    u64 indirect_offset = 0;

    const RHI::GPUBuffer* count_buffer = nullptr;
    u64 count_offset = 0;

    u32 max_draw_count = 0;
};

// How a draw combines what it writes with what the target holds. Alpha blends by
// the alpha of the draw, and Additive adds the draw to the target.
enum class BlendMode : u8
{
    Opaque,
    Alpha,
    Additive
};

struct GraphicsPipelineKey
{
    u64 vertex_shader = 0;
    u64 fragment_shader = 0;
    RHI::GPUCullMode cull = RHI::GPUCullMode::Back;
    RHI::GPUCompareOp compare_op = RHI::GPUCompareOp::Greater;
    BlendMode blend = BlendMode::Opaque;
    bool depth_test = true;
    bool depth_write = true;
    bool wireframe = false;
    bool line_list = false;
    RHI::GPUFormat color_formats[RHI::MAX_COLOR_ATTACHMENT_COUNT] = {};
    u32 color_format_count = 1;
    RHI::GPUFormat depth_format = RHI::GPUFormat::Unknown;

    bool operator==(const GraphicsPipelineKey&) const = default;
};

struct GraphicsPipelineKeyHash
{
    size_t operator()(const GraphicsPipelineKey& key) const
    {
        size_t hash = static_cast<size_t>(key.vertex_shader);
        hash = hash * 31u + static_cast<size_t>(key.fragment_shader);
        hash = hash * 31u + static_cast<size_t>(key.cull);
        hash = hash * 31u + static_cast<size_t>(key.compare_op);
        hash = hash * 31u + static_cast<size_t>(key.blend);
        hash = hash * 31u + (key.depth_test ? 1u : 0u);
        hash = hash * 31u + (key.depth_write ? 1u : 0u);
        hash = hash * 31u + (key.wireframe ? 1u : 0u);
        hash = hash * 31u + (key.line_list ? 1u : 0u);
        for (u32 index = 0; index < key.color_format_count; ++index)
        {
            hash = hash * 31u + static_cast<size_t>(key.color_formats[index]);
        }

        hash = hash * 31u + static_cast<size_t>(key.depth_format);
        return hash;
    }
};

struct GraphicsPipeline
{
    std::unique_ptr<RHI::GPUGraphicsPipeline> pipeline;
};

struct ComputePipeline
{
    std::unique_ptr<RHI::GPUComputePipeline> pipeline;
};

struct PipelineCache
{
    std::unordered_map<GraphicsPipelineKey, GraphicsPipeline, GraphicsPipelineKeyHash> entries;
    std::unordered_map<u64, ComputePipeline> compute_entries;
};

struct DispatchCommand
{
    const RHI::GPUComputePipeline* pipeline = nullptr;

    u32 group_count_x = 1;
    u32 group_count_y = 1;
    u32 group_count_z = 1;
};

// CPU-side image: the asset a texture is uploaded from.
// How the texels of a bitmap are stored. Every cooked bitmap is block compressed
// except a font atlas, whose distances block compression would break. Mirrored by
// BitmapFormat in the assets module of the rocket package.
enum class BitmapFormat : u32
{
    // Four bytes per texel.
    RGBA8 = 0,

    // 4x4 blocks of 16 bytes holding red and green, such as the X and Y of a
    // normal.
    BC5 = 1,

    // 4x4 blocks of 16 bytes holding all four channels.
    BC7 = 2
};

// How a loaded bitmap is kept, set per asset when it is cooked. Mirrored by
// BitmapFlags in the assets module of the rocket package.
enum class BitmapFlags : u32
{
    None = 0,

    // The texels stay in cpu_texels once the texture is uploaded, as cooked.
    CpuReadable = 1u << 0
};

inline constexpr u32 AllBitmapFlags = static_cast<u32>(BitmapFlags::CpuReadable);

inline bool HasBitmapFlags(BitmapFlags flags, BitmapFlags wanted)
{
    return (static_cast<u32>(flags) & static_cast<u32>(wanted)) == static_cast<u32>(wanted);
}

// A cooked bitmap, whose texels follow in the bulk section. AssetCompiler_WriteBitmap
// writes the same fields.
struct Bitmap
{
    // 'BMAP' read as a little-endian u32: the header of a cooked bitmap.
    static constexpr u32 AssetMagic = 0x50414D42u;
    static constexpr u32 AssetVersion = 5;
    static constexpr std::string_view AssetName = "Bitmap";

    u32 width = 0;

    u32 height = 0;

    BitmapFormat format = BitmapFormat::RGBA8;

    u32 mip_count = 0;

    BitmapFlags flags = BitmapFlags::None;

    // The texels of every mip, largest first, which load into the upload ring. A
    // mip is half the size of the one before it, down to 1x1, and a block
    // compressed mip is stored as whole 4x4 blocks. The bitmap has no color space:
    // the material that samples it says how its texels are read.
    BulkData texels;

    // The texels laid out as texels describes, kept for a CpuReadable bitmap and
    // empty for any other. Filled on load, not cooked.
    std::vector<u8> cpu_texels;

    friend Archive& operator<<(Archive& archive, Bitmap& bitmap)
    {
        archive << bitmap.width << bitmap.height << bitmap.format << bitmap.mip_count << bitmap.flags << bitmap.texels.offset << bitmap.texels.size;
        return archive;
    }

    // The texture of a loaded bitmap, which lives in Graphics under the ID of
    // the asset.
    static Task<bool> OnLoaded(u64 id, Bitmap& bitmap, const BulkReader& bulk);
    static void OnUnloaded(u64 id);

    static u64 GetMemorySize(const Bitmap& bitmap)
    {
        return sizeof(Bitmap) + bitmap.texels.size + bitmap.cpu_texels.size();
    }
};

// How many bytes the mip of the bitmap takes: four a texel for RGBA8, and 16 a
// whole 4x4 block for BC5 and BC7.
inline u64 GetBitmapMipSize(const Bitmap& bitmap, u32 mip)
{
    const u64 width = (std::max)(bitmap.width >> mip, 1u);
    const u64 height = (std::max)(bitmap.height >> mip, 1u);

    return bitmap.format == BitmapFormat::RGBA8 ? width * height * 4 : ((width + 3) / 4) * ((height + 3) / 4) * 16;
}

// Where the mip starts in the texels of the bitmap, after every larger mip.
inline u64 GetBitmapMipOffset(const Bitmap& bitmap, u32 mip)
{
    u64 offset = 0;

    for (u32 larger = 0; larger < mip; ++larger)
    {
        offset += GetBitmapMipSize(bitmap, larger);
    }

    return offset;
}

// The bytes of one mip of a CpuReadable bitmap, or an empty span for a bitmap
// that keeps no texels or has no such mip.
inline std::span<const u8> GetBitmapMipTexels(const Bitmap& bitmap, u32 mip)
{
    if (mip >= bitmap.mip_count || bitmap.cpu_texels.empty())
    {
        return {};
    }

    const u64 offset = GetBitmapMipOffset(bitmap, mip);
    const u64 size = GetBitmapMipSize(bitmap, mip);

    return offset + size <= bitmap.cpu_texels.size() ? std::span<const u8>(bitmap.cpu_texels).subspan(offset, size) : std::span<const u8>();
}

// How a material map's texels are read: sRGB color is decoded to linear by the
// sampler, and linear data such as normals is read as stored. Mirrored by
// ColorSpace in the assets module of the rocket package.
enum class ColorSpace : u8
{
    Linear = 0,
    SRGB = 1
};

// The parameters of a material as the G-buffer shader reads them: the head of
// MaterialData in Common/Types.hlsl, so the std430 rules apply.
struct MaterialParameters
{
    Vector4 base_color;
    Vector3 emissive;
    float metallic;
    float roughness;
    float normal_scale;
    float occlusion_strength;
    u32 padding;
};

// A texture a material samples, the UV set it samples it with, how often it repeats
// over one unit of that set, and how its texels are read. A bitmap of 0 samples the
// default texture of the map.
struct MaterialMap
{
    u64 bitmap;
    float uv_scale;
    u8 uv_set;
    ColorSpace color_space;
};

// A glTF metallic-roughness material. A cooked material is this struct as laid
// out in memory, so it loads with one copy. AssetCompiler_WriteMaterial writes the same
// layout.
struct Material
{
    // 'MATL' read as a little-endian u32: the header of a cooked material.
    static constexpr u32 AssetMagic = 0x4C54414Du;
    static constexpr u32 AssetVersion = 3;
    static constexpr std::string_view AssetName = "Material";

    MaterialParameters parameters;

    MaterialMap base_color_map;

    // Roughness in green and metallic in blue.
    MaterialMap metallic_roughness_map;
    MaterialMap normal_map;

    // Occlusion in red.
    MaterialMap occlusion_map;
    MaterialMap emissive_map;
};

static_assert(sizeof(MaterialParameters) == 48);
static_assert(sizeof(MaterialMap) == 16);
static_assert(sizeof(Material) == 128);

// What a slot without a material, and an instance without a parent, draws with: a
// white dielectric with no maps.
extern const Material DefaultMaterial;

enum class ShaderStage : u8
{
    Vertex,
    Fragment,
    Compute
};

enum class ShaderFormat : u8
{
    SPIRV,
    DXIL
};

struct Shader
{
    static constexpr u32 AssetMagic = 0x52444853u;
    static constexpr u32 AssetVersion = 1;
    static constexpr std::string_view AssetName = "Shader";

    ShaderStage stage = ShaderStage::Vertex;
    ShaderFormat format = ShaderFormat::SPIRV;
    std::vector<u8> bytecode;

    friend Archive& operator<<(Archive& archive, Shader& shader)
    {
        archive << shader.stage << shader.format << shader.bytecode;
        return archive;
    }

    static Task<bool> OnLoaded(u64 id, Shader& shader, const BulkReader& bulk);
    static void OnUnloaded(u64 id);

    static u64 GetMemorySize(const Shader& shader)
    {
        return sizeof(Shader) + shader.bytecode.size();
    }
};

struct Texture2D
{
    std::unique_ptr<RHI::GPUTexture> image;
    std::unique_ptr<RHI::GPUSampler> sampler;

    // The slot of the texture in the bindless array. A texture with an sRGB view
    // has it in the slot right after, so a material map reads texture_index + 1 to
    // have the sampler decode sRGB to linear.
    u32 texture_index = InvalidResourceIndex;
    u32 sampler_index = InvalidResourceIndex;

    // Storage image descriptor of every mip, for textures created with the UAV flag.
    std::vector<u32> rw_texture_indices;

    bool IsValid() const
    {
        return image != nullptr &&
            sampler != nullptr &&
            texture_index != InvalidResourceIndex &&
            sampler_index != InvalidResourceIndex;
    }
};

struct Vertex
{
    Vector3 position;
    Vector3 normal;
    Color32 color;

    // TEXCOORD_0 and TEXCOORD_1 of the source model: a material map picks one by
    // its UV set.
    Vector2 uv0;
    Vector2 uv1;

    // xyz along +u of the UV set of the normal map, w the sign of the bitangent, as
    // glTF stores TANGENT.
    Vector4 tangent;
};

static_assert(sizeof(Vertex) == 60);

struct Face
{
    uint32_t index_data[3];
};

struct AABB
{
    Vector3 min;
    Vector3 max;
};

struct Ray
{
    // Origin point
    Vector3 origin;

    // Direction vector
    Vector3 direction;
};

struct RayHit
{
    RayHit()
        : hit(false)
        , distance(FLT_MAX)
        , position()
        , normal()
        , face(nullptr)
    {
    }

    // Is this ray hit valid?
    bool hit;

    // Distance traversed by ray
    float distance;

    // Point of intersection with face
    Vector3f position;

    // Surface normal at the hit point
    Vector3f normal;

    // ID of face
    const Face* face;
};

struct Plane
{
    // Outward normal
    Vector3 normal;

    // Signed distance from the world origin to the plane
    float distance;
};

// A range of the indices of a mesh, drawn and culled on its own. The first index
// is relative to the first index of the mesh.
struct Submesh
{
    u32 first_index;
    u32 index_count;

    AABB aabb;

    // Index into Mesh::material_slots.
    u32 material_slot;
};

// A material of a mesh, which the submeshes that name its index are drawn with.
struct MaterialSlot
{
    // HashName of the name of the material in the source model, so code and levels
    // can name a slot.
    u64 name;

    // The asset ID of the material the slot draws with, or 0 for DefaultMaterial.
    u64 material;
};

/**
 * CPU-side triangle mesh data.
 *
 * The same mesh representation is used for models and transient UI geometry.
 * UI vertices store their texture coordinates in the normal.xyz slot so their
 * byte layout remains identical to model vertices.
 */
struct Mesh
{
    // 'MESH' read as a little-endian u32: the header of a cooked mesh.
    static constexpr u32 AssetMagic = 0x4853454Du;
    static constexpr u32 AssetVersion = 4;
    static constexpr std::string_view AssetName = "Mesh";

    // The geometry of a mesh built at runtime. Empty in a loaded mesh asset, whose
    // vertices and indices load from its bulk section into the geometry pools.
    std::vector<Vertex> vertices;
    std::vector<Face> faces;
    std::vector<Submesh> submeshes;
    std::vector<MaterialSlot> material_slots;

    AABB aabb;

    // The vertices of a mesh asset, followed by its indices, which load straight
    // into the upload ring.
    u32 vertex_count;
    u32 index_count;
    BulkData geometry;

    // The layout AssetCompiler_WriteMesh writes: the bounds, the vertex and index counts and
    // the range of the geometry, then the submeshes and the material slots as
    // arrays of Submesh and MaterialSlot.
    friend Archive& operator<<(Archive& archive, Mesh& mesh)
    {
        archive << mesh.aabb.min << mesh.aabb.max << mesh.vertex_count << mesh.index_count << mesh.geometry.offset << mesh.geometry.size << mesh.submeshes << mesh.material_slots;
        return archive;
    }

    static Task<bool> OnLoaded(u64 id, Mesh& mesh, const BulkReader& bulk);
    static void OnUnloaded(u64 id);

    static u64 GetMemorySize(const Mesh& mesh)
    {
        return sizeof(Mesh) + mesh.geometry.size;
    }
};

/**
 * GPU-resident counterpart of a Mesh asset.
 *
 * The vertices and indices live in the shared geometry pools, so every model
 * can be drawn from one index buffer. The vertex pool is addressed by the
 * shaders through its buffer device address (vertex pulling); the submeshes are
 * kept so drawing and culling do not need the CPU mesh.
 */
struct Model
{
    // Its vertices and indices in the pools: the offset is the first one, the size how many.
    BlockAllocator::Block vertices;
    BlockAllocator::Block indices;

    AABB aabb;

    std::vector<Submesh> submeshes;

    // The asset ID of the material of each slot of the mesh, 0 for DefaultMaterial.
    std::vector<u64> materials;
};

// An instance of a model in the top level acceleration structure. The custom
// index is read back from a hit by a shader, and has 24 bits.
struct TopLevelInstance
{
    Matrix4x4f transform;
    u64 model = 0;
    u32 custom_index = 0;
};

// The top level acceleration structure of a frame: the buffer it is built in,
// which the passes that trace into it read with GPUAccessType::AccelerationStructureRead,
// and the bindless slot a shader looks it up by.
struct TopLevelAS
{
    BufferHandle buffer;
    u32 index = InvalidResourceIndex;
};

struct Frustum
{
    // Left, right, top, bottom, near, far
    Plane planes[6];
};

// The part of the render target a view is drawn into, in pixels.
struct Viewport
{
    Vector2i extent;
};

struct RayQuery
{
    Ray ray;
    const uint32_t* ignored_actors;
    uint32_t ignored_actor_count;
    uint32_t collision_channels;
    float max_distance;
};

struct FontGlyph
{
    u32 unicode;

    float advance;

    float plane_bounds_left;

    float plane_bounds_bottom;

    float plane_bounds_right;

    float plane_bounds_top;

    float atlas_bounds_left;

    float atlas_bounds_bottom;

    float atlas_bounds_right;

    float atlas_bounds_top;
};

struct FontData
{
    float width = 0.0f;

    float height = 0.0f;

    float scale = 0.0f;

    float range = 0.0f;

    float line_height = 0.0f;

    float ascender = 0.0f;

    float descender = 0.0f;

    float underline_y = 0.0f;

    float underline_thickness = 0.0f;
};

// Every font is cooked with the printable ASCII characters, so a glyph is found
// at its code point minus FontFirstGlyph.
inline constexpr u32 FontFirstGlyph = 32;
inline constexpr u32 FontGlyphCount = 95;

// A cooked font is this struct as laid out in memory, so it loads with one copy.
// AssetCompiler_WriteFont writes the same layout.
struct Font
{
    // 'FONT' read as a little-endian u32: the header of a cooked font.
    static constexpr u32 AssetMagic = 0x544E4F46u;
    static constexpr u32 AssetVersion = 2;
    static constexpr std::string_view AssetName = "Font";

    // The asset ID of the atlas bitmap, which is also the key of its texture.
    u64 atlas;

    FontData data;

    FontGlyph glyphs[FontGlyphCount];

    // A loaded font is found in Graphics under the ID of its asset, which is what
    // the UI reads its glyphs from.
    static Task<bool> OnLoaded(u64 id, Font& font, const BulkReader& bulk);
    static void OnUnloaded(u64 id);
};
