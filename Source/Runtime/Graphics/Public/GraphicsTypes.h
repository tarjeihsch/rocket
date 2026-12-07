#pragma once

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <Archive.h>
#include <BulkData.h>
#include <Color.h>
#include <Common/RHI.h>
#include <CoreTypes.h>
#include <Jobs/Task.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>
#include <Stats.h>
#include <Utils/BlockAllocator.h>

#include "GraphicsMacros.h"

inline constexpr u32 InvalidResourceIndex = 0xFFFFFFFFu;

class FrameAllocator;
class PassContext;
class RenderGraph;
struct GraphBuffer;
struct GraphTexture;
struct Texture2D;

struct TextureHandle
{
    u32 index = InvalidResourceIndex;

    bool IsValid() const;

    bool operator==(const TextureHandle&) const = default;
};

struct BufferHandle
{
    u32 index = InvalidResourceIndex;

    bool IsValid() const;

    bool operator==(const BufferHandle&) const = default;
};

// An entry of the pipeline cache, which is invalid while the shaders of the pipeline are not
// loaded. Shader hot reload rebuilds the entry, so a handle stays usable.
struct GraphicsPipelineHandle
{
    u32 index = InvalidResourceIndex;

    bool IsValid() const;

    bool operator==(const GraphicsPipelineHandle&) const = default;
};

struct ComputePipelineHandle
{
    u32 index = InvalidResourceIndex;

    bool IsValid() const;

    bool operator==(const ComputePipelineHandle&) const = default;
};

// Eight bytes of push data: the GPU address of data a shader reads, or two packed values.
struct ShaderBufferReference
{
    u64 address = 0;

    ShaderBufferReference Offset(u64 bytes) const;

    bool operator==(const ShaderBufferReference&) const = default;
};

// The bindless texture and sampler indices carried in shader data.
struct ShaderTextureReference
{
    u32 texture_index = InvalidResourceIndex;
    u32 sampler_index = InvalidResourceIndex;
};

struct Frame
{
    RenderGraph& graph;
    FrameAllocator& upload;
    u64 number = 0;
    Vector2i extent;

    TextureHandle back_buffer;
    BufferHandle vertex_pool;
    BufferHandle index_pool;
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

    // Runs even when nothing reads what it writes.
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

struct PassDesc
{
    PassInfo info;

    std::span<const TextureUse> textures;
    std::span<const BufferUse> buffers;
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

enum class BlendMode : u8
{
    Opaque,
    Alpha,
    Additive
};

// A pass that draws one triangle over the target with Fullscreen.vert and the fragment shader.
struct FullscreenPassDesc
{
    PassInfo info;

    TextureHandle target;
    RHI::GPUFormat target_format = RHI::GPUFormat::Unknown;
    RHI::GPULoadOp load_op = RHI::GPULoadOp::DontCare;
    BlendMode blend = BlendMode::Opaque;

    u64 fragment_shader = 0;

    std::span<const TextureUse> textures;
    std::span<const BufferUse> buffers;

    u32 width = 0;
    u32 height = 0;
};

// The samplers every texture is read with, bound once at these indices.
enum class SamplerType : u8
{
    LinearClamp,
    LinearRepeat,
    PointClamp,
    PointRepeat,
    AnisotropicRepeat,

    Count
};

struct GraphicsPipelineKey
{
    u64 vertex_shader = 0;
    u64 fragment_shader = 0;

    RHI::GPUFormat color_formats[RHI::MAX_COLOR_ATTACHMENT_COUNT] = {};
    u32 color_format_count = 1;
    RHI::GPUFormat depth_format = RHI::GPUFormat::Unknown;

    RHI::GPUCullMode cull = RHI::GPUCullMode::Back;
    bool wireframe = false;
    bool line_list = false;

    bool depth_test = true;
    bool depth_write = true;
    RHI::GPUCompareOp compare_op = RHI::GPUCompareOp::Greater;

    BlendMode blend = BlendMode::Opaque;

    bool operator==(const GraphicsPipelineKey&) const = default;
};

// An indexed draw names its index buffer, as Frame::index_pool for the meshes. An indirect draw
// is indexed, and reads its arguments and count from the buffers. The buffers are among those
// the pass declares.
struct DrawCommand
{
    GraphicsPipelineHandle pipeline;

    // x, y, width and height. A width of 0 is the whole pass.
    Vector4i scissor;

    u32 vertex_count = 0;
    u32 instance_count = 1;
    u32 first_vertex = 0;
    u32 first_instance = 0;

    BufferHandle index_buffer;
    u32 index_count = 0;
    u32 first_index = 0;
    i32 vertex_offset = 0;

    BufferHandle indirect_buffer;
    u64 indirect_offset = 0;
    BufferHandle count_buffer;
    u64 count_offset = 0;
    u32 max_draw_count = 0;
};

struct DispatchCommand
{
    ComputePipelineHandle pipeline;

    u32 group_count_x = 1;
    u32 group_count_y = 1;
    u32 group_count_z = 1;
};

// A resource as a frame uses it.
struct TextureNode
{
    std::string name;
    RHI::GPUTexture* image = nullptr;

    // Null for an imported raw image.
    Texture2D* texture = nullptr;

    // Null for an import.
    GraphTexture* owned = nullptr;

    RHI::GPUTextureLayout initial_layout = RHI::GPUTextureLayout::Undefined;
    RHI::GPUTextureLayout final_layout = RHI::GPUTextureLayout::Undefined;
    RHI::GPUTextureLayout layout = RHI::GPUTextureLayout::Undefined;
    ResourceUsage last_usage = ResourceUsage::Read;
};

struct BufferNode
{
    std::string name;
    RHI::GPUBuffer* buffer = nullptr;
    GraphBuffer* owned = nullptr;

    RHI::GPUAccessType initial_access = RHI::GPUAccessType::Undefined;
    RHI::GPUAccessType final_access = RHI::GPUAccessType::Undefined;
    RHI::GPUAccessType access = RHI::GPUAccessType::Undefined;
    ResourceUsage last_usage = ResourceUsage::Read;
};

enum class PassType : u8
{
    Render,
    Compute,
    Copy
};

struct PassRecord
{
    PassType type = PassType::Render;
    std::string name;
    bool side_effect = false;

    // The attachments, for a render pass.
    RenderPassDesc render;

    std::vector<TextureUse> textures;
    std::vector<BufferUse> buffers;
    std::vector<u32> dependencies;

    std::move_only_function<void(PassContext&)> callback;

    // What the pass has bound while it records.
    RHI::GPUCommandList* command_list = nullptr;
    const RHI::GPUGraphicsPipeline* bound_pipeline = nullptr;
    const RHI::GPUBuffer* bound_index_buffer = nullptr;
    Vector4i bound_scissor;
};

// What a pool holds where nothing was written, as it grows into memory nothing wrote.
enum class BufferPoolMemory
{
    Undefined,

    // Zeroed when the graph imports the pool, before the writes of the frame.
    Zeroed
};

struct TextureReadbackImage
{
    u32 width = 0;
    u32 height = 0;
    RHI::GPUFormat format = RHI::GPUFormat::Unknown;

    // The frame the copy was requested in.
    u64 frame = 0;

    // Rows packed tightly.
    std::span<const u8> pixels;
};

// The GPU timestamps of a span of the frame, which go to the stat once the GPU has finished it.
struct GPUTiming
{
    StatCycle* stat;
    u32 begin;
    u32 end;
};

enum class BitmapFormat : u32
{
    // Four bytes per texel.
    RGBA8 = 0,

    // 4x4 blocks of 16 bytes holding red and green, such as the X and Y of a normal.
    BC5 = 1,

    // 4x4 blocks of 16 bytes holding all four channels.
    BC7 = 2
};

enum class BitmapFlags : u32
{
    None = 0,

    // The texels stay in cpu_texels once the texture is uploaded, as cooked.
    CpuReadable = 1u << 0
};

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

    // The texels of every mip, largest first. A mip is half the size of the one before it, down
    // to 1x1, and a block compressed mip is stored as whole 4x4 blocks. The bitmap has no color
    // space: the material that samples it says how its texels are read.
    BulkData texels;

    // The texels laid out as texels describes, kept for a CpuReadable bitmap. Filled on load.
    std::vector<u8> cpu_texels;

    friend Archive& operator<<(Archive& archive, Bitmap& bitmap);

    // The texture of a loaded bitmap lives in Graphics under the ID of the asset.
    static Task<bool> OnLoaded(u64 id, Bitmap& bitmap, const BulkReader& bulk);
    static void OnUnloaded(u64 id);

    static u64 GetMemorySize(const Bitmap& bitmap);
};

enum class ShaderStage : u8
{
    Vertex,
    Fragment,
    Compute
};

enum class ShaderFormat : u8
{
    SPIRV
};

struct Shader
{
    static constexpr u32 AssetMagic = 0x52444853u;
    static constexpr u32 AssetVersion = 1;
    static constexpr std::string_view AssetName = "Shader";

    ShaderStage stage = ShaderStage::Vertex;
    ShaderFormat format = ShaderFormat::SPIRV;
    std::vector<u8> bytecode;

    friend Archive& operator<<(Archive& archive, Shader& shader);

    static Task<bool> OnLoaded(u64 id, Shader& shader, const BulkReader& bulk);
    static void OnUnloaded(u64 id);

    static u64 GetMemorySize(const Shader& shader);
};

struct Vertex
{
    Vector3 position;
    Vector3 normal;
    Color32 color;

    // TEXCOORD_0 and TEXCOORD_1 of the source model: a material map picks one by its UV set.
    Vector2 uv0;
    Vector2 uv1;

    // xyz along +u of the UV set of the normal map, w the sign of the bitangent, as glTF stores
    // TANGENT.
    Vector4 tangent;
};

struct Face
{
    u32 index_data[3];
};

struct AABB
{
    Vector3 min;
    Vector3 max;
};

// A range of the indices of a mesh, drawn and culled on its own. The first index is relative to
// the first index of the mesh.
struct Submesh
{
    u32 first_index;
    u32 index_count;

    AABB aabb;

    // Index into Mesh::material_slots.
    u32 material_slot;
};

struct MaterialSlot
{
    // HashName of the name of the material in the source model, so code and levels can name a
    // slot.
    u64 name;

    // The asset ID of the material the slot draws with, or 0 for the default.
    u64 material;
};

// Where the vertices and indices of a mesh lie in the geometry pools, in items.
struct MeshAllocation
{
    BlockAllocator::Block vertices;
    BlockAllocator::Block indices;
};

// A triangle mesh, built at runtime or loaded as an asset. Once the geometry is in the shared
// pools the mesh is resident: FindMesh gives it with its allocation and without its CPU geometry.
// Shaders pull vertices from the vertex pool by address, and draws index the one index pool.
struct Mesh
{
    // 'MESH' read as a little-endian u32: the header of a cooked mesh.
    static constexpr u32 AssetMagic = 0x4853454Du;
    static constexpr u32 AssetVersion = 4;
    static constexpr std::string_view AssetName = "Mesh";

    // The geometry of a mesh built at runtime. Empty in a mesh asset, whose geometry loads from
    // its bulk section.
    std::vector<Vertex> vertices;
    std::vector<Face> faces;
    std::vector<Submesh> submeshes;
    std::vector<MaterialSlot> material_slots;

    AABB aabb;

    // The vertices of a mesh asset, followed by its indices.
    u32 vertex_count = 0;
    u32 index_count = 0;
    BulkData geometry;

    MeshAllocation allocation;

    bool IsResident() const;

    friend Archive& operator<<(Archive& archive, Mesh& mesh);

    static Task<bool> OnLoaded(u64 id, Mesh& mesh, const BulkReader& bulk);
    static void OnUnloaded(u64 id);

    static u64 GetMemorySize(const Mesh& mesh);
};

#if RK_HWRT
// A mesh in the top level acceleration structure. The custom index, of 24 bits, is what a shader
// reads back from a hit.
struct HWRTInstance
{
    Matrix4x4f transform;
    u64 mesh = 0;
    u32 custom_index = 0;
};

// The top level acceleration structure of a frame: the buffer it is built in, which passes that
// trace read with GPUAccessType::AccelerationStructureRead, and its bindless slot.
struct HWRTScene
{
    BufferHandle buffer;
    u32 index = InvalidResourceIndex;
};
#endif
