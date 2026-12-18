#pragma once

#include <algorithm>
#include <array>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <Archive.h>
#include <BulkData.h>
#include <Color.h>
#include <Common/RHITypes.h>
#include <CoreTypes.h>
#include <Hash.h>
#include <Jobs/Task.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>

#include "GraphicsMacros.h"

inline constexpr u32 InvalidResourceIndex = 0xFFFFFFFFu;

struct ShaderTextureReference
{
    u32 texture_index = InvalidResourceIndex;
    u32 sampler_index = InvalidResourceIndex;

    bool IsValid() const
    {
        return texture_index != InvalidResourceIndex;
    }
};

namespace Graphics
{
    inline constexpr u32 FramesInFlight = GRAPHICS_FRAMES_IN_FLIGHT;
    inline constexpr u32 MaxColorAttachments = GRAPHICS_MAX_COLOR_ATTACHMENTS;
    inline constexpr u32 PushConstantSize = GRAPHICS_PUSH_CONSTANT_SIZE;

    enum class MemoryUsage : u8
    {
        DeviceLocal,
        HostUpload,
        HostReadback,

        // Written through host, read by the GPU, and never freed. Frame arrays are for this frame
        // only. Using one after Present fails the stale-handle check.
        Frame
    };

    enum class ImageUsage : u8
    {
        None        = 0,
        Sampled     = 1u << 0,
        Storage     = 1u << 1,
        ColorTarget = 1u << 2,
        DepthTarget = 1u << 3
    };

    constexpr ImageUsage operator|(ImageUsage a, ImageUsage b)
    {
        return static_cast<ImageUsage>(static_cast<u8>(a) | static_cast<u8>(b));
    }

    // A sampler's bindless index is its value, so shaders can name it directly.
    enum class Sampler : u8
    {
        LinearClamp,
        LinearWrap,
        PointClamp,
        PointWrap,
        Anisotropic,
        Count
    };

    enum class Blend : u8
    {
        Opaque,
        Alpha,
        Additive,

        // The target times the output.
        Multiply
    };

    // The blend of each color attachment, in the order the pass gives them. One blend sets all
    // of them; a list sets the first ones and leaves the rest opaque.
    struct BlendTargets
    {
        std::array<Blend, MaxColorAttachments> targets = {};

        constexpr BlendTargets() = default;

        constexpr BlendTargets(Blend all)
        {
            targets.fill(all);
        }

        constexpr BlendTargets(std::initializer_list<Blend> each)
        {
            std::copy(each.begin(), each.end(), targets.begin());
        }

        constexpr Blend operator[](u32 index) const
        {
            return targets[index];
        }

        constexpr bool operator==(const BlendTargets&) const = default;
    };

    enum class ResourceAccess : u16
    {
        Undefined        = 0,
        CopySrc          = 1u << 0,
        CopyDst          = 1u << 1,
        ComputeRead      = 1u << 2,
        ComputeReadWrite = 1u << 3,
        GraphicsRead     = 1u << 4,
        IndexRead        = 1u << 5,
        IndirectRead     = 1u << 6,
        ColorAttachment  = 1u << 7,
        DepthAttachment  = 1u << 8,
        Present          = 1u << 9
    };

    enum class LoadOp : u8
    {
        Load,
        Clear,
        DontCare
    };

    enum class StoreOp : u8
    {
        Store,
        DontCare
    };

    struct Handle
    {
        u32 index = InvalidResourceIndex;
        u32 generation = 0;
    };

    template <typename T>
    struct Array
    {
        Handle handle;
        u64 address = 0;
        u64 count = 0;
        T* host = nullptr;

        bool IsValid() const
        {
            return handle.index != InvalidResourceIndex;
        }

        u64 GetByteSize() const
        {
            return count * sizeof(T);
        }

        std::span<T> HostSpan() const
        {
            return host != nullptr ? std::span<T>(host, static_cast<size_t>(count)) : std::span<T>();
        }
    };

    struct Image
    {
        Handle handle;
        u32 width = 0;
        u32 height = 0;
        u32 mips = 0;
        u32 layers = 0;
        RHI::GPUFormat format = RHI::GPUFormat::Unknown;
        u32 texture_index = InvalidResourceIndex;
        u32 storage_index = InvalidResourceIndex;

        bool IsValid() const
        {
            return handle.index != InvalidResourceIndex;
        }

        ShaderTextureReference GetReference(Sampler sampler = Sampler::LinearClamp) const
        {
            return { texture_index, static_cast<u32>(sampler) };
        }
    };

    // A rectangle of an atlas bitmap, which the UI draws as an image.
    struct Sprite
    {
        u64 atlas = 0;

        // Left, top, width and height as fractions of the atlas, from its top left.
        Vector4 uv_rect;

        // In pixels of the atlas.
        Vector2 size;
    };

    struct ImageDesc
    {
        u32 width = 1;
        u32 height = 1;
        u32 mips = 1;
        u32 layers = 1;
        RHI::GPUFormat format = RHI::GPUFormat::RGBA8_UNORM;
        ImageUsage usage = ImageUsage::Sampled;
        const char* name = nullptr;
    };

    enum class ShaderKind : u8
    {
        Raster,
        Compute
    };

    // A zero width or height covers the whole render area.
    struct ShaderViewport
    {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        float min_depth = 0.0f;
        float max_depth = 1.0f;
    };

    // A zero width or height covers the whole render area.
    struct ShaderScissor
    {
        i32 x = 0;
        i32 y = 0;
        u32 width = 0;
        u32 height = 0;
    };

    // The paths name shader assets, and the strings outlive the shader.
    // How a parameter is laid out in the push constants, as the shader must declare it.
    enum class ShaderParameterType : u8
    {
        Pointer,
        TextureReference,
        U32,
        I32,
        U64,
        Float,
        Float2,
        Float3,
        Float4,

        // Column-major, HLSL's default.
        Float4x4,
    };

    struct ShaderParameter
    {
        std::string_view name;
        ShaderParameterType type = ShaderParameterType::U32;
        u32 offset = 0;

        // The size of an element, for a pointer.
        u32 stride = 0;
    };

    struct ShaderDesc
    {
        const char* name = nullptr;
        ShaderKind kind = ShaderKind::Raster;
        std::string_view vertex;
        std::string_view fragment;
        std::string_view compute;
        BlendTargets blend;
        RHI::GPUCullMode cull = RHI::GPUCullMode::None;
        RHI::GPUFrontFace front_face = RHI::GPUFrontFace::CounterClockwise;
        RHI::GPUPrimitiveTopology topology = RHI::GPUPrimitiveTopology::TriangleList;
        bool depth_test = false;
        bool depth_write = false;
        RHI::GPUCompareOp depth_compare = RHI::GPUCompareOp::Less;
        ShaderViewport viewport;
        ShaderScissor scissor;
        std::span<const ShaderParameter> parameters;
        u32 push_size = 0;
    };

    struct ClearColor
    {
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        float a = 1.0f;
    };

    struct ColorAttachment
    {
        Image image;
        LoadOp load = LoadOp::Clear;
        StoreOp store = StoreOp::Store;
        ClearColor clear_value;
    };

    struct DepthAttachment
    {
        Image image;
        LoadOp load = LoadOp::Clear;
        StoreOp store = StoreOp::Store;
        float clear_depth = 1.0f;
        u32 clear_stencil = 0;
    };

    // The render area is the first attachment's size unless render_width and render_height are set.
    struct RasterPassDesc
    {
        std::span<const ColorAttachment> color_attachments;
        const DepthAttachment* depth_attachment = nullptr;
        u32 render_width = 0;
        u32 render_height = 0;
    };

    struct DrawIndirectCommand
    {
        u32 vertex_count = 0;
        u32 instance_count = 0;
        u32 first_vertex = 0;
        u32 first_instance = 0;
    };

    struct DrawIndexedIndirectCommand
    {
        u32 index_count = 0;
        u32 instance_count = 0;
        u32 first_index = 0;
        i32 vertex_offset = 0;
        u32 first_instance = 0;
    };

    struct DispatchIndirectCommand
    {
        u32 x = 0;
        u32 y = 0;
        u32 z = 0;
    };
}

enum class BitmapFormat : u32
{
    RGBA8 = 0,
    BC5 = 1,
    BC7 = 2
};

enum class BitmapFlags : u32
{
    None = 0,
    CpuReadable = 1u << 0
};

struct Bitmap
{
    static constexpr u32 AssetMagic = 0x50414D42u;
    static constexpr u32 AssetVersion = 6;
    static constexpr std::string_view AssetName = "Bitmap";

    u32 width = 0;
    u32 height = 0;
    BitmapFormat format = BitmapFormat::RGBA8;
    u32 mip_count = 0;
    BitmapFlags flags = BitmapFlags::None;
    BulkData texels;
    std::vector<u8> cpu_texels;
    Graphics::Image image;

    static void Serialize(auto& archive, auto& bitmap)
    {
        archive.Serialize(bitmap.width);
        archive.Serialize(bitmap.height);
        archive.Serialize(bitmap.format);
        archive.Serialize(bitmap.mip_count);
        archive.Serialize(bitmap.flags);
        archive.Serialize(bitmap.texels.offset);
        archive.Serialize(bitmap.texels.size);
    }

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

// A named rectangle of a sprite sheet's atlas, in pixels from its top left.
struct SpriteRect
{
    std::string name;
    u32 x = 0;
    u32 y = 0;
    u32 width = 0;
    u32 height = 0;

    static void Serialize(auto& archive, auto& rect)
    {
        archive.Serialize(rect.name);
        archive.Serialize(rect.x);
        archive.Serialize(rect.y);
        archive.Serialize(rect.width);
        archive.Serialize(rect.height);
    }
};

// Named sprites cut from one atlas bitmap, as a font's glyphs are cut from its atlas. The atlas
// is a dependency, so it is loaded before the sheet. The sprites are sorted by name.
struct SpriteSheet
{
    static constexpr u32 AssetMagic = 0x54525053u;
    static constexpr u32 AssetVersion = 1;
    static constexpr std::string_view AssetName = "SpriteSheet";

    u64 atlas = 0;
    std::vector<SpriteRect> sprites;

    static void Serialize(auto& archive, auto& sheet)
    {
        archive.Serialize(sheet.atlas);
        archive.Serialize(sheet.sprites);
    }

    static u64 GetMemorySize(const SpriteSheet& sheet);
};

struct Shader
{
    static constexpr u32 AssetMagic = 0x52444853u;
    static constexpr u32 AssetVersion = 2;
    static constexpr std::string_view AssetName = "Shader";

    ShaderStage stage = ShaderStage::Vertex;
    ShaderFormat format = ShaderFormat::SPIRV;
    std::vector<u8> bytecode;

    static void Serialize(auto& archive, auto& shader)
    {
        archive.Serialize(shader.stage);
        archive.Serialize(shader.format);
        archive.Serialize(shader.bytecode);
    }

    static u64 GetMemorySize(const Shader& shader);
};
