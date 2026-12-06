#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <unordered_map>
#include <vector>

#include <CoreTypes.h>
#include <Graphics.h>
#include <GraphicsTypes.h>
#include <Hash.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>

#include "RenderingMacros.h"

// How a material map's texels are read: sRGB color is decoded to linear by the
// sampler, and linear data such as normals is read as stored.
enum class ColorSpace : u8
{
    Linear = 0,
    SRGB = 1
};

// The parameters of a material as the G-buffer shader reads them, so the
// std430 rules apply.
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
// out in memory, so it loads with one copy. AssetCompiler::WriteMaterial writes the same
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

namespace Rendering
{
    inline constexpr u32 DefaultLayer = 1u << 0;
    inline constexpr u32 AllLayers = ~0u;

    enum class LightType : u8
    {
        Directional,
        Point,
        Spot
    };

    enum class DebugView : u8
    {
        None,
        BaseColor,
        Normal,
        Metallic,
        Roughness,
        Occlusion,
        Emissive,
        Depth,
        Lighting,

        Count
    };

    enum class ViewTarget : u8
    {
        BackBuffer,
        Texture
    };

    struct InstanceHandle
    {
        u32 id = 0;

        bool IsValid() const
        {
            return id != 0;
        }

        bool operator==(const InstanceHandle&) const = default;
    };

    struct LightHandle
    {
        u32 id = 0;

        bool IsValid() const
        {
            return id != 0;
        }

        bool operator==(const LightHandle&) const = default;
    };

    struct ViewHandle
    {
        u32 id = 0;

        bool IsValid() const
        {
            return id != 0;
        }

        bool operator==(const ViewHandle&) const = default;
    };

    struct InstanceParams
    {
        bool visible = true;
        bool cast_shadows = true;
        u32 layers = DefaultLayer;
    };

    struct LightParams
    {
        LightType type = LightType::Point;
        Vector3 color = Vector3(1.0f, 1.0f, 1.0f);
        float intensity = 100.0f;
        Vector3 position;
        Vector3 direction = Vector3(0.0f, -1.0f, 0.0f);
        float range = 10.0f;
        float inner_angle = 0.4f;
        float outer_angle = 0.6f;
        bool cast_shadows = false;
    };

    struct EnvironmentParams
    {
        Vector3 sky_zenith = Vector3(0.25f, 0.45f, 0.85f);
        Vector3 sky_horizon = Vector3(0.70f, 0.80f, 0.95f);
        Vector3 ground = Vector3(0.30f, 0.27f, 0.25f);
        float intensity = 5000.0f;
    };

    struct ViewParams
    {
        Matrix4x4 camera = Matrix4x4::Identity();
        float vertical_fov = 1.0f;
        float near_plane = 0.1f;
        ViewTarget target = ViewTarget::BackBuffer;
        Vector2i extent;
        u32 layers = AllLayers;
        float exposure = 15.0f;
        bool shadows = true;
        DebugView debug_view = DebugView::None;
    };

    struct ViewMatrices
    {
        Matrix4x4 view;
        Matrix4x4 projection;
        Matrix4x4 view_projection;
        Matrix4x4 inverse_view_projection;
        Vector3 position;
        Vector2i extent;
    };

    struct SceneTextures
    {
        TextureHandle depth;
        TextureHandle gbuffer_a;
        TextureHandle gbuffer_b;
        TextureHandle gbuffer_c;
        TextureHandle scene_color;
        TextureHandle target;
    };

    struct PassContext
    {
        RenderGraph* graph = nullptr;
        ViewHandle view;
        const ViewMatrices* matrices = nullptr;
        const SceneTextures* textures = nullptr;
    };

    inline constexpr u32 HandleSlotBits = 20;
    inline constexpr u32 HandleSlotMask = (1u << HandleSlotBits) - 1;
    inline constexpr u32 HandleGenerationMask = (1u << (32 - HandleSlotBits)) - 1;

    constexpr u32 PackHandle(u32 slot, u32 generation)
    {
        return (slot & HandleSlotMask) | ((generation & HandleGenerationMask) << HandleSlotBits);
    }

    constexpr u32 GetHandleSlot(u32 id)
    {
        return id & HandleSlotMask;
    }

    constexpr u32 GetHandleGeneration(u32 id)
    {
        return id >> HandleSlotBits;
    }

    // Generations run from 1 and wrap back to 1, so no live handle is 0.
    template<typename T>
    class SlotMap
    {
    public:
        explicit SlotMap(u32 capacity)
            : capacity((std::min)(capacity, HandleSlotMask + 1))
        {
        }

        // 0 when every slot is taken.
        u32 Add(T value)
        {
            u32 slot;

            if (!free_slots.empty())
            {
                slot = free_slots.back();
                free_slots.pop_back();
            }
            else if (slots.size() < capacity)
            {
                slot = static_cast<u32>(slots.size());
                slots.emplace_back();
            }
            else
            {
                return 0;
            }

            Slot& entry = slots[slot];
            entry.value = std::move(value);
            entry.used = true;
            ++count;

            return PackHandle(slot, entry.generation);
        }

        T* Find(u32 id)
        {
            const u32 slot = GetHandleSlot(id);

            if (id == 0 || slot >= slots.size() || !slots[slot].used || slots[slot].generation != GetHandleGeneration(id))
            {
                return nullptr;
            }

            return &slots[slot].value;
        }

        const T* Find(u32 id) const
        {
            return const_cast<SlotMap*>(this)->Find(id);
        }

        bool Remove(u32 id)
        {
            if (Find(id) == nullptr)
            {
                return false;
            }

            Slot& entry = slots[GetHandleSlot(id)];
            entry.value = T();
            entry.used = false;
            entry.generation = entry.generation == HandleGenerationMask ? 1 : entry.generation + 1;

            free_slots.push_back(GetHandleSlot(id));
            --count;

            return true;
        }

        // Calls the function with the handle and the value of every live slot, in slot order.
        template<typename Function>
        void ForEach(Function&& function)
        {
            for (u32 slot = 0; slot < slots.size(); ++slot)
            {
                if (slots[slot].used)
                {
                    function(PackHandle(slot, slots[slot].generation), slots[slot].value);
                }
            }
        }

        void Clear()
        {
            slots.clear();
            free_slots.clear();
            count = 0;
        }

        u32 GetCount() const { return count; }

    private:
        struct Slot
        {
            T value = T();
            u32 generation = 1;
            bool used = false;
        };

        std::vector<Slot> slots;
        std::vector<u32> free_slots;
        u32 capacity = 0;
        u32 count = 0;
    };

    // The GPU structs, mirrored in Assets/Shaders/Rendering/RenderingTypes.hlsl. No member is a
    // float3 followed by another vector, so std430 and scalar layouts agree.
    inline constexpr u32 InstanceVisible = 1u << 0;
    inline constexpr u32 InstanceCastShadows = 1u << 1;

    struct GPUInstance
    {
        // The rows of the world matrix without its last row.
        Vector4f world[3];
        u32 flags = 0;
        u32 layers = 0;
        u32 padding[2] = {};
    };

    // One per submesh of an instance. An index count of 0 is no draw, which is what a freed
    // or never written record holds.
    struct GPUDrawRecord
    {
        u32 instance = 0;
        u32 first_index = 0;
        u32 index_count = 0;
        i32 vertex_offset = 0;

        // The submesh bounds in model space.
        Vector3f center;
        u32 material = 0;
        Vector3f extent;
        u32 padding = 0;
    };

    // VkDrawIndexedIndirectCommand, which the culling pass writes.
    struct GPUDrawArgs
    {
        u32 index_count;
        u32 instance_count;
        u32 first_index;
        i32 vertex_offset;
        u32 first_instance;
    };

    enum class MaterialMapSlot : u32
    {
        BaseColor,
        MetallicRoughness,
        Normal,
        Occlusion,
        Emissive,

        Count
    };

    struct GPUMaterialMap
    {
        u32 texture_index = InvalidResourceIndex;
        u32 sampler_index = InvalidResourceIndex;
        float uv_scale = 1.0f;
        u32 uv_set = 0;
    };

    struct GPUMaterial
    {
        Vector4f base_color;
        Vector3f emissive;
        float metallic = 0.0f;
        float roughness = 0.0f;
        float normal_scale = 0.0f;
        float occlusion_strength = 0.0f;
        u32 padding = 0;
        GPUMaterialMap maps[static_cast<u32>(MaterialMapSlot::Count)];
    };

    struct GPULight
    {
        // Color times intensity: lux for a directional light, candela for the others.
        Vector3f color;
        u32 type = 0;
        Vector3f position;
        float range = 0.0f;

        // The way the light travels.
        Vector3f direction;
        float padding0 = 0.0f;

        // A spot's cone: cos of the outer angle, and 1 / (cos inner - cos outer).
        float cos_outer = 0.0f;
        float cone_scale = 0.0f;
        float padding1[2] = {};
    };

    // Left, right, bottom, top and near. Reverse-Z with an infinite far plane has no far plane.
    using FrustumPlanes = std::array<Vector4f, 5>;

    // What every pass of a view reads.
    struct GPUView
    {
        Vector4f view_projection[4];
        Vector4f inverse_view_projection[4];
        Vector4f frustum_planes[5];

        // xyz the camera position, w the exposure.
        Vector4f camera;

        // Nits.
        Vector4f sky_zenith;
        Vector4f sky_horizon;
        Vector4f ground;

        u32 width = 0;
        u32 height = 0;
        u32 layers = 0;
        u32 light_count = 0;
    };

    static_assert(sizeof(GPUInstance) == 64);
    static_assert(sizeof(GPUDrawRecord) == 48);
    static_assert(sizeof(GPUDrawArgs) == 20);
    static_assert(sizeof(GPUMaterialMap) == 16);
    static_assert(sizeof(GPUMaterial) == 128);
    static_assert(sizeof(GPULight) == 64);
    static_assert(sizeof(GPUView) == 288);

    // A lookup of the textures by key, which ResolveMaterial resolves the maps through.
    using TextureLookup = std::function<const Texture2D*(u64 key)>;

    struct InstanceRecord
    {
        u64 mesh = 0;
        Matrix4x4 transform = Matrix4x4::Identity();
        InstanceParams params;

        // Per material slot, 0 where the mesh's own material is drawn.
        std::vector<u64> material_overrides;

        // The materials the draw records hold, by asset ID.
        std::vector<u64> materials;

        BlockAllocator::Block gpu_instance;
        BlockAllocator::Block draw_records;

        // Waiting for its mesh to become resident.
        bool pending = false;
        bool dirty = false;
    };

    struct LightRecord
    {
        LightParams params;
    };

    struct ViewRecord
    {
        ViewParams params;
        ViewMatrices matrices;

        // The texture of a Texture view, which its last frame drew.
        const Texture2D* texture = nullptr;
    };

    struct MaterialEntry
    {
        BlockAllocator::Block block;
        u32 references = 0;
        bool resolved = false;
    };

    // The scene buffers of the frame, imported into its graph.
    struct SceneBuffers
    {
        BufferHandle instances;
        BufferHandle draw_records;
        BufferHandle materials;

        // Every record below it is written, or zero.
        u32 draw_record_count = 0;

        BufferSlice lights;
        u32 light_count = 0;
    };

    // The pools hand out blocks, and the GPU index of an instance, record or material is the
    // offset of its block.
    struct Scene
    {
        SlotMap<InstanceRecord> instances{ RENDERING_MAX_INSTANCES };
        SlotMap<LightRecord> lights{ RENDERING_MAX_LIGHTS };
        SlotMap<ViewRecord> views{ RENDERING_MAX_VIEWS };

        EnvironmentParams environment;

        BufferPool<GPUInstance> instance_pool;
        BufferPool<GPUDrawRecord> draw_record_pool;
        BufferPool<GPUMaterial> material_pool;

        // How much of each pool the GPU has zeroed, in items.
        u64 zeroed_instances = 0;
        u64 zeroed_draw_records = 0;
        u64 zeroed_materials = 0;

        std::vector<u32> dirty_instances;
        std::vector<u32> pending_instances;

        std::unordered_map<u64, MaterialEntry> materials;
        std::vector<u64> unresolved_materials;

        u64 uploaded_frame = ~0ull;
        SceneBuffers buffers;

        bool initialized = false;
    };

    // The 1x1 flat normal a material's normal map samples when it has no bitmap, which the module
    // creates as it starts.
    constexpr u64 DefaultNormalTextureKey = HashName("DefaultNormalTexture");

    // The shaders of the passes, which load with the module.
    constexpr u64 CullingShaderKey = HashName("Rocket/Shaders/Rendering/Culling.comp.shader");
    constexpr u64 GBufferVertexShaderKey = HashName("Rocket/Shaders/Rendering/GBuffer.vert.shader");
    constexpr u64 GBufferFragmentShaderKey = HashName("Rocket/Shaders/Rendering/GBuffer.frag.shader");
    constexpr u64 LightingShaderKey = HashName("Rocket/Shaders/Rendering/Lighting.comp.shader");
    constexpr u64 SkyShaderKey = HashName("Rocket/Shaders/Rendering/Sky.comp.shader");
    constexpr u64 TonemapFragmentShaderKey = HashName("Rocket/Shaders/Rendering/Tonemap.frag.shader");

    inline constexpr u64 ShaderKeys[] =
    {
        CullingShaderKey,
        GBufferVertexShaderKey,
        GBufferFragmentShaderKey,
        LightingShaderKey,
        SkyShaderKey,
        TonemapFragmentShaderKey
    };

    // The most lights the lighting pass loops over per pixel.
    inline constexpr u32 MaxShadedLights = 256;
}
