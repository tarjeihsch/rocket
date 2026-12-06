#include "Graphics.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <Assertion.h>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Application.h>
#include <Asset.h>
#include <Common/RHI.h>
#include <Jobs/JobResume.h>
#include <Jobs/JobSystem.h>
#include <Jobs/Task.h>
#include <Log.h>
#include <Math/MathUtils.h>
#include <Module.h>
#include <Stats.h>
#include <TickScheduler.h>
#include <Utils/Thread.h>
#include <Window.h>

#include "Macros.h"
#include <GraphicsUtils.h>

namespace
{
    // Every texture takes a pair of slots: its regular view and its sRGB view.
    constexpr u32 TextureSlotStride = 2;

    constexpr u32 PersistentTextureCount = 1984;
    constexpr u32 TransientTextureCount = 64;

    constexpr u32 PersistentSamplerCount = 992;
    constexpr u32 TransientSamplerCount = 32;

    constexpr float MaxAnisotropy = 16.0f;

    constexpr u32 PersistentBufferCount = 8;
    constexpr u32 TransientBufferCount = 24;

    constexpr u32 TransientRWTextureCount = 32;

    // The vertices and indices the geometry pools have room for at first. They
    // grow by half whenever a mesh does not fit.
    constexpr u32 VertexPoolCapacity = 1u << 19;
    constexpr u32 IndexPoolCapacity = 1u << 21;

    constexpr u32 UploadFrameCapacity = (GRAPHICS_TRANSIENT_BUFFER_CAPACITY + GRAPHICS_TRANSIENT_BUFFER_ALIGNMENT - 1) & ~(GRAPHICS_TRANSIENT_BUFFER_ALIGNMENT - 1);

    // The staging memory of the uploads in flight. It holds the largest cooked
    // bitmap twice over, so the next asset can fill its block while the last one
    // copies.
    constexpr u64 UploadRingCapacity = 64ull << 21;

    // Every block of the ring starts where a copy of any texel format can read from.
    constexpr u64 UploadAlignment = 16;

    // The batches of uploads the transfer queue can have in flight, each recorded
    // into a command list of its own.
    constexpr u32 UploadCommandListCount = 3;

    class DescriptorAllocator
    {
    public:
        // Hands out every stride-th index of the range.
        DescriptorAllocator(u32 begin, u32 count, u32 stride = 1)
        {
            in_use.reserve(count / stride);
            free.reserve(count / stride);

            for (u32 index = count / stride; index > 0; --index)
            {
                free.push_back(begin + (index - 1) * stride);
            }
        }

        u32 Allocate()
        {
            if (free.empty())
            {
                return InvalidResourceIndex;
            }

            const u32 index = free.back();
            free.pop_back();
            in_use.push_back(index);

            return index;
        }

        void Release(u32 index)
        {
            const auto position = std::find(in_use.begin(), in_use.end(), index);
            ensure(position != in_use.end());

            *position = in_use.back();
            in_use.pop_back();
            free.push_back(index);
        }

        u32 GetCapacity() const
        {
            return static_cast<u32>(in_use.size() + free.size());
        }

    private:
        std::vector<u32> in_use;
        std::vector<u32> free;
    };

    struct DescriptorRegistry
    {
        DescriptorAllocator persistent_textures{ 0, PersistentTextureCount, TextureSlotStride };
        DescriptorAllocator transient_textures{ PersistentTextureCount, TransientTextureCount, TextureSlotStride };

        DescriptorAllocator persistent_samplers{ 0, PersistentSamplerCount };
        DescriptorAllocator transient_samplers{ PersistentSamplerCount, TransientSamplerCount };

        DescriptorAllocator persistent_buffers{ 0, PersistentBufferCount };
        DescriptorAllocator transient_buffers{ PersistentBufferCount, TransientBufferCount };

        DescriptorAllocator transient_rw_textures{ 0, TransientRWTextureCount };

        // The slots of the top level acceleration structures, of which a frame has one.
        DescriptorAllocator acceleration_structures{ 0, 1 };
    };

    DescriptorRegistry& GetDescriptorRegistry()
    {
        static DescriptorRegistry registry;
        return registry;
    }

    // The memory the resources of Graphics are created in, kept apart by what the
    // resources are for.
    struct MemoryPools
    {
        // The render graph's textures and buffers.
        std::unique_ptr<RHI::GPUMemoryPool> render_graph;

        // The buffers the CPU fills for the GPU to read: the upload ring and the
        // frame upload buffer.
        std::unique_ptr<RHI::GPUMemoryPool> upload;

        // The vertex and index buffers of the geometry pools.
        std::unique_ptr<RHI::GPUMemoryPool> geometry;

        // The textures of bitmaps.
        std::unique_ptr<RHI::GPUMemoryPool> textures;

        // The acceleration structures.
        std::unique_ptr<RHI::GPUMemoryPool> acceleration_structures;
    };

    struct FrameUpload
    {
        UploadBuffer buffer;
        std::unique_ptr<RHI::GPUCommandList> command_list;
        std::unique_ptr<RHI::GPUFence> fence;
        u64 value = 0;
    };

    // A block of the upload ring and the copies that read it.
    struct Upload
    {
        // Where the block starts in the ring.
        u64 offset = 0;

        // How far the ring is taken up to the end of the block.
        u64 end = 0;

        // The fence value the copies signal, 0 until a flush records them.
        u64 value = 0;
    };

    // A texture being uploaded, and its block of the ring, which its texels are
    // written into mip after mip, the way a bitmap holds them.
    struct TextureUpload
    {
        Texture2D texture;
        Upload* upload = nullptr;
        u8* texels = nullptr;
    };

    // A coroutine waiting for the GPU to signal a fence value.
    struct UploadWait
    {
        u64 value;
        std::coroutine_handle<> coroutine;
    };

    // The uploads handed to the transfer queue. Their staging memory is one ring
    // buffer, mapped for good: an upload takes a block of it, and gives the block
    // back once the fence reaches the value its copies signal.
    struct UploadQueue
    {
        std::unique_ptr<RHI::GPUBuffer> ring_buffer;
        u8* ring_data = nullptr;

        // How far blocks have been taken and given back, counted from the start of
        // the first lap around the ring.
        u64 head = 0;
        u64 tail = 0;

        std::unique_ptr<RHI::GPUFence> fence;
        u64 last_value = 0;

        // In the order their blocks were taken, which is the order the blocks are
        // given back in, so an upload still being filled holds back the ones after
        // it.
        std::deque<Upload> uploads;

        // The batch that signals a value records into the list at the value modulo
        // the count, which the batch UploadCommandListCount values before it last
        // recorded into.
        std::array<std::unique_ptr<RHI::GPUCommandList>, UploadCommandListCount> command_lists;

        // The uploads waiting for the next flush to record their copies.
        std::vector<std::coroutine_handle<>> recorders;

        // The textures the graphics queue has yet to acquire, and the newest fence
        // value the next frame waits for before it draws what was uploaded.
        std::vector<RHI::GPUTextureBarrier> acquires;
        u64 acquire_value = 0;

        // The coroutines waiting for the GPU to reach a value, and whether the job
        // that polls the fence for them is queued.
        std::vector<UploadWait> waits;
        bool polling = false;
    };

    // The copies queued into buffers, and the bytes of each frame they are copied from, which
    // the frame takes from the start of its own staging buffer. The staging buffers are made by
    // the first frame that copies, and stay mapped.
    struct BufferUploadState
    {
        BufferUploadQueue queue;
        std::unique_ptr<RHI::GPUBuffer> staging[RHI::CONCURRENT_FRAME_COUNT];
        u8* staging_data[RHI::CONCURRENT_FRAME_COUNT] = {};

        // How many bytes of its staging buffer the frame has taken.
        u64 used = 0;
    };

    MemoryPools s_memory_pools;
    FrameUpload s_frame_upload;
    UploadQueue s_upload_queue;
    BufferPool<Vertex> s_vertex_pool;
    BufferPool<u32> s_index_pool;
    BufferUploadState s_buffer_uploads;
    DeferredReleaseQueue s_deferred_releases;

    struct FrameState
    {
        // The main window, or nullptr when the frames are rendered without one.
        OSWindow* window = nullptr;
        DelegateHandle resize_handle;
        DelegateHandle vsync_handle;

        // The extent the back buffers are made at when the swapchain is next resized, which
        // SetBackBufferExtent sets: the window as it is resized, or without one, the host. The
        // swapchain holds the extent they have.
        Vector2i target_extent;

        RHI::GPUSwapchain* swapchain = nullptr;
        RHI::GPUCommandList* command_list = nullptr;
        RenderGraph* graph = nullptr;

        // The back buffers no longer match: a target extent was set, or the swapchain
        // reported that it is out of date.
        bool swapchain_stale = false;
        bool active = false;
    };

    FrameState s_frame;

    DECLARE_STAT_GROUP(GPU, "GPU (3 frames late)");

    DECLARE_FLOAT_STAT(FrameTime, "Frame Time (ms)", GPU);
    DECLARE_FLOAT_STAT(FPS, "FPS", GPU);

    DECLARE_COUNTER_STAT(DrawCalls, "Draw Calls", GPU);
    DECLARE_COUNTER_STAT(BatchDrawCalls, "Batch Draw Calls", GPU);
    DECLARE_COUNTER_STAT(Instances, "Instances", GPU);
    DECLARE_COUNTER_STAT(Vertices, "Vertices", GPU);
    DECLARE_COUNTER_STAT(Triangles, "Triangles", GPU);

    DECLARE_COUNTER_STAT(RenderPasses, "Render Passes", GPU);
    DECLARE_COUNTER_STAT(ComputePasses, "Compute Passes", GPU);
    DECLARE_COUNTER_STAT(CopyPasses, "Copy Passes", GPU);
    DECLARE_COUNTER_STAT(CulledPasses, "Culled Passes", GPU);

    DECLARE_FLOAT_STAT(RenderGraphMemory, "VRAM Render Graph (MB)", GPU);
    DECLARE_FLOAT_STAT(UploadMemory, "VRAM Upload (MB)", GPU);
    DECLARE_FLOAT_STAT(GeometryMemory, "VRAM Geometry (MB)", GPU);
    DECLARE_FLOAT_STAT(TextureMemory, "VRAM Textures (MB)", GPU);
    DECLARE_FLOAT_STAT(AccelerationStructureMemory, "VRAM Accel. Structures (MB)", GPU);

    // A span of the frame between two of its timestamps, whose time goes to the stat
    // once the GPU has finished the frame.
    struct GPUTiming
    {
        StatCycle* stat;
        u32 begin;
        u32 end;
    };

    // One list per frame in flight, as the timestamps of a frame are read when its
    // slot comes round again.
    std::array<std::vector<GPUTiming>, RHI::CONCURRENT_FRAME_COUNT> s_gpu_timings;

    // The key owns the name the stat points at.
    std::unordered_map<std::string, std::unique_ptr<StatCycle>> s_gpu_stats;

    std::vector<GPUTiming>& GetFrameGPUTimings()
    {
        return s_gpu_timings[RHI::GetFrameCounter() % RHI::CONCURRENT_FRAME_COUNT];
    }

    StatCycle* GetGPUStat(const std::string& name)
    {
        const auto [entry, inserted] = s_gpu_stats.try_emplace(name);

        if (inserted)
        {
            entry->second = std::make_unique<StatCycle>(entry->first.c_str(), StatGroup_GPU);
        }

        return entry->second.get();
    }

    // The copy a frame requested, in the read-back buffer of its slot.
    struct ReadbackSlot
    {
        std::unique_ptr<RHI::GPUBuffer> buffer;
        u64 buffer_size = 0;

        RHI::GPUTextureCopyFootprint footprint;
        TextureReadback readback;

        bool pending = false;
    };

    struct ReadbackState
    {
        // One slot per frame in flight, as the GPU has finished the copy of a frame
        // when its slot comes round again.
        std::array<ReadbackSlot, RHI::CONCURRENT_FRAME_COUNT> slots;

        // The newest finished copy, which the pixels of latest point at.
        std::vector<u8> pixels;
        TextureReadback latest;
        bool has_latest = false;

        // The texture the C bridge asked for, which the end of the next frame reads back.
        std::string requested_texture;
        bool requested_back_buffer = false;
        bool requested = false;
    };

    ReadbackState s_readback;

    // Takes the copy out of the current frame slot, whose GPU work has finished,
    // packing its rows tightly.
    void RetireReadback()
    {
        ReadbackSlot& slot = s_readback.slots[RHI::GetCurrentFrame()];

        if (!slot.pending)
        {
            return;
        }

        const RHI::GPUTextureCopyFootprint& footprint = slot.footprint;
        s_readback.pixels.resize(footprint.row_size * footprint.row_count);

        const u8* source = static_cast<const u8*>(slot.buffer->Lock());

        for (u32 row = 0; row < footprint.row_count; ++row)
        {
            std::memcpy(
                s_readback.pixels.data() + row * footprint.row_size,
                source + row * footprint.row_pitch,
                footprint.row_size);
        }

        slot.buffer->Unlock();
        slot.pending = false;

        s_readback.latest = slot.readback;
        s_readback.latest.pixels = s_readback.pixels;
        s_readback.has_latest = true;
    }

    // The longest side of a stat thumbnail, in pixels.
    constexpr u32 ThumbnailSize = 320;

    // The size of each stat thumbnail texture in FindTexture, under its key.
    std::unordered_map<u64, std::pair<u32, u32>> s_thumbnail_sizes;

    // Matches StatThumbnailParams in StatThumbnail.comp.hlsl.
    struct StatThumbnailParams
    {
        u32 source_index = 0;
        u32 mask_index = InvalidResourceIndex;
        u32 target_index = 0;
        u32 view = 0;
        u32 source_width = 0;
        u32 source_height = 0;
        u32 mask_width = 0;
        u32 mask_height = 0;
        u32 width = 0;
        u32 height = 0;
    };

    u64 GetThumbnailKey(const StatImageArray& stat, u32 image)
    {
        return HashName(stat.GetImages()[image].name, HashName(stat.GetName(), HashName("StatImage")));
    }

    // The size of the thumbnail of an image, which keeps its aspect.
    std::pair<u32, u32> GetThumbnailSize(u32 width, u32 height)
    {
        const u32 longest = Math::Max(width, height);

        if (longest <= ThumbnailSize)
        {
            return { width, height };
        }

        return {
            Math::Max(1u, static_cast<u32>(static_cast<u64>(width) * ThumbnailSize / longest)),
            Math::Max(1u, static_cast<u32>(static_cast<u64>(height) * ThumbnailSize / longest))
        };
    }

    // The memory a pool holds, in megabytes, which is 0 for a pool not created yet.
    float GetPoolMegabytes(const RHI::GPUMemoryPool* pool)
    {
        if (pool == nullptr)
        {
            return 0.0f;
        }

        return static_cast<float>(RHI::GetRHI()->GetMemoryPoolUsage(pool) / (1024.0 * 1024.0));
    }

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

    PipelineCache s_pipeline_cache;

    std::unordered_map<u64, std::unique_ptr<RHI::GPUShader>> s_shaders;

    std::unordered_map<u64, Texture2D> s_textures;
    std::unordered_map<u64, Mesh> s_meshes;
    std::unordered_map<u64, Font> s_fonts;

    // The instances a top level structure is built from in a frame, and the size of
    // the slice of them each frame in flight writes.
    constexpr u32 MaxTopLevelInstances = 1u << 14;
    constexpr u64 TopLevelInstanceSliceSize = static_cast<u64>(MaxTopLevelInstances) * RHI::ACCELERATION_STRUCTURE_INSTANCE_SIZE;

    // An acceleration structure and the buffer it is built in, which it is destroyed
    // before.
    struct StructureStorage
    {
        std::unique_ptr<RHI::GPUBuffer> buffer;
        std::unique_ptr<RHI::GPUAccelerationStructure> structure;

        u64 scratch_size = 0;
    };

    struct AccelerationStructures
    {
        // The bottom level structure of each mesh under its key, and the keys of the
        // ones the next frame builds.
        std::unordered_map<u64, StructureStorage> bottom_levels;
        std::vector<u64> pending;

        StructureStorage top_level;
        std::unique_ptr<RHI::GPUAccelerationStructureBuilder> top_level_builder;
        u32 top_level_index = InvalidResourceIndex;

        // The instances of the top level structure, a slice of them for each frame in
        // flight.
        std::unique_ptr<RHI::GPUBuffer> instance_buffer;
    };

    AccelerationStructures s_acceleration_structures;

    // Creates the buffer an acceleration structure of the sizes is built in.
    StructureStorage CreateStructureStorage(RHI::GPUAccelerationStructureType type, const RHI::GPUAccelerationStructureSizes& sizes, const char* debug_name)
    {
        RHI::GPUBufferDesc desc = RHI::GPUBufferDesc::DefaultBuffer(sizes.structure_size, RHI::GPUBufferFlag::AccelerationStructure);
        desc.pool = s_memory_pools.acceleration_structures.get();

        StructureStorage storage;
        storage.buffer.reset(RHI::GetRHI()->CreateBuffer(desc));
        storage.buffer->SetDebugName(debug_name);

        storage.structure.reset(RHI::GetRHI()->CreateAccelerationStructure(type, storage.buffer.get()));
        storage.structure->SetDebugName(debug_name);

        storage.scratch_size = sizes.scratch_size;

        return storage;
    }

    // The builder of the geometry of the mesh in the geometry pools, one for each
    // submesh. It holds the addresses of the pools, so it is made when it is used.
    std::unique_ptr<RHI::GPUAccelerationStructureBuilder> CreateBottomLevelBuilder(const Mesh& mesh)
    {
        std::unique_ptr<RHI::GPUAccelerationStructureBuilder> builder(RHI::GetRHI()->CreateAccelerationStructureBuilder(RHI::GPUAccelerationStructureType::BottomLevel));

        for (const Submesh& submesh : mesh.submeshes)
        {
            RHI::GPUAccelerationStructureTriangles triangles;
            triangles.vertex_buffer = s_vertex_pool.GetBuffer();
            triangles.vertex_offset = mesh.allocation.vertices.offset * sizeof(Vertex);
            triangles.vertex_format = RHI::GPUFormat::RGB32_FLOAT;
            triangles.vertex_stride = sizeof(Vertex);
            triangles.vertex_count = static_cast<u32>(mesh.allocation.vertices.size);
            triangles.index_buffer = s_index_pool.GetBuffer();
            triangles.index_offset = (mesh.allocation.indices.offset + submesh.first_index) * sizeof(u32);
            triangles.index_count = submesh.index_count;

            builder->AddTriangles(triangles);
        }

        return builder;
    }

    // Creates the bottom level structure of the mesh, which the next frame builds.
    void CreateBottomLevel(u64 key)
    {
        s_acceleration_structures.bottom_levels[key] = CreateStructureStorage(RHI::GPUAccelerationStructureType::BottomLevel, CreateBottomLevelBuilder(s_meshes.at(key))->GetSizes(), "BLAS");
        s_acceleration_structures.pending.push_back(key);
    }

    enum class PassType : u8
    {
        Render,
        Compute,
        Copy
    };

    struct TextureResource
    {
        TextureHandle handle;

        std::string name;

        std::unique_ptr<Texture2D> owned_texture;
        Texture2D* external_texture = nullptr;
        RHI::GPUTexture* raw_texture = nullptr;

        RHI::GPUTextureDesc desc;
        RHI::GPUSamplerDesc sampler_desc;

        RHI::GPUTextureLayout initial_layout = RHI::GPUTextureLayout::Undefined;
        RHI::GPUTextureLayout final_layout = RHI::GPUTextureLayout::Undefined;
        RHI::GPUTextureLayout current_layout = RHI::GPUTextureLayout::Undefined;

        ResourceUsage last_usage = ResourceUsage::Read;

        bool imported = false;
        bool used = false;
    };

    struct BufferResource
    {
        BufferHandle handle;

        std::string name;

        std::unique_ptr<RHI::GPUBuffer> owned_buffer;
        RHI::GPUBuffer* external_buffer = nullptr;

        RHI::GPUBufferDesc desc;

        RHI::GPUAccessType initial_access = RHI::GPUAccessType::Undefined;
        RHI::GPUAccessType final_access = RHI::GPUAccessType::Undefined;
        RHI::GPUAccessType current_access = RHI::GPUAccessType::Undefined;

        ResourceUsage last_usage = ResourceUsage::Read;

        u32 buffer_index = InvalidResourceIndex;

        bool imported = false;
        bool used = false;
    };

    struct PassRecord
    {
        PassType type = PassType::Render;

        std::string name;
        bool side_effect = false;

        RenderPassDesc render_desc;

        std::vector<TextureUse> textures;
        std::vector<BufferUse> buffers;
        std::vector<u32> dependencies;

        DrawList draw_list;

        RenderPassCallback render_callback;
        ComputePassCallback compute_callback;
        CopyPassCallback copy_callback;
    };

    bool TextureDescMatches(const RHI::GPUTextureDesc& left, const RHI::GPUTextureDesc& right)
    {
        return left.format == right.format &&
            left.flags == right.flags &&
            left.dimension == right.dimension &&
            left.width == right.width &&
            left.height == right.height &&
            left.depth == right.depth &&
            left.mip_level_count == right.mip_level_count &&
            left.layer_count == right.layer_count &&
            left.sample_count == right.sample_count;
    }

    bool SamplerDescMatches(const RHI::GPUSamplerDesc& left, const RHI::GPUSamplerDesc& right)
    {
        return left.minFilter == right.minFilter &&
            left.magFilter == right.magFilter &&
            left.mipFilter == right.mipFilter &&
            left.addressU == right.addressU &&
            left.addressV == right.addressV &&
            left.addressW == right.addressW &&
            left.mipLodBias == right.mipLodBias &&
            left.minLod == right.minLod &&
            left.maxLod == right.maxLod &&
            left.maxAnisotropy == right.maxAnisotropy &&
            left.compareOp == right.compareOp &&
            left.borderColor == right.borderColor &&
            left.anisotropyEnable == right.anisotropyEnable &&
            left.compareEnable == right.compareEnable;
    }

    bool BufferDescMatches(const RHI::GPUBufferDesc& left, const RHI::GPUBufferDesc& right)
    {
        return left.size == right.size &&
            left.heap_type == right.heap_type &&
            left.flags == right.flags;
    }

    RHI::GPUTexture* GetTextureImage(const TextureResource& resource)
    {
        if (resource.owned_texture)
        {
            return resource.owned_texture->image.get();
        }

        if (resource.external_texture)
        {
            return resource.external_texture->image.get();
        }

        return resource.raw_texture;
    }

    RHI::GPUBuffer* GetBufferData(const BufferResource& resource)
    {
        return resource.owned_buffer ? resource.owned_buffer.get() : resource.external_buffer;
    }

    void ReleaseOwnedTexture(TextureResource& resource)
    {
        if (!resource.owned_texture)
        {
            return;
        }

        DescriptorRegistry& registry = GetDescriptorRegistry();

        if (resource.owned_texture->texture_index != InvalidResourceIndex)
        {
            registry.transient_textures.Release(resource.owned_texture->texture_index);
        }

        if (resource.owned_texture->sampler_index != InvalidResourceIndex)
        {
            registry.transient_samplers.Release(resource.owned_texture->sampler_index);
        }

        for (const u32 rw_texture_index : resource.owned_texture->rw_texture_indices)
        {
            registry.transient_rw_textures.Release(rw_texture_index);
        }

        resource.owned_texture.reset();
    }

    void ClearTextureResource(TextureResource& resource)
    {
        ReleaseOwnedTexture(resource);

        resource.external_texture = nullptr;
        resource.raw_texture = nullptr;
        resource.current_layout = RHI::GPUTextureLayout::Undefined;
        resource.last_usage = ResourceUsage::Read;
        resource.imported = false;
        resource.used = false;
    }

    void ReleaseOwnedBuffer(BufferResource& resource)
    {
        if (!resource.owned_buffer)
        {
            return;
        }

        if (resource.buffer_index != InvalidResourceIndex)
        {
            GetDescriptorRegistry().transient_buffers.Release(resource.buffer_index);
        }

        resource.owned_buffer.reset();
        resource.buffer_index = InvalidResourceIndex;
    }

    void ClearBufferResource(BufferResource& resource)
    {
        ReleaseOwnedBuffer(resource);

        resource.external_buffer = nullptr;
        resource.current_access = RHI::GPUAccessType::Undefined;
        resource.last_usage = ResourceUsage::Read;
        resource.imported = false;
        resource.used = false;
    }

    // Gives back the blocks of the uploads the GPU has finished, in the order they
    // were taken.
    void RetireUploads()
    {
        const u64 completed_value = s_upload_queue.fence->GetCompletedValue();

        while (!s_upload_queue.uploads.empty() &&
            s_upload_queue.uploads.front().value != 0 &&
            s_upload_queue.uploads.front().value <= completed_value)
        {
            Upload& upload = s_upload_queue.uploads.front();

            s_upload_queue.tail = upload.end;
            s_upload_queue.uploads.pop_front();
        }
    }

    // Resumes each coroutine waiting for a value the GPU has reached, and polls again
    // while any are left. The poll is a job of the main lane, so it runs in the
    // frame's pump, and in whatever waits on the main thread meanwhile.
    void PollUploads(void*)
    {
        JobSystem& jobs = JobSystem::Get();
        const u64 completed_value = s_upload_queue.fence->GetCompletedValue();

        // A coroutine resumes as a job of its own, behind the jobs already queued, so
        // one waiting for ring space lets the uploads holding the space make progress.
        std::erase_if(s_upload_queue.waits, [&](const UploadWait& wait)
        {
            if (wait.value > completed_value)
            {
                return false;
            }

            jobs.Schedule(MakeResumeJob(wait.coroutine), JobLane::Main);
            return true;
        });

        s_upload_queue.polling = !s_upload_queue.waits.empty();

        if (s_upload_queue.polling)
        {
            jobs.Schedule(Job{ PollUploads, nullptr }, JobLane::Main);
        }
    }

    // Suspends a coroutine until the GPU has signalled the value. It resumes in a
    // later pump of the main thread, never in place, so a coroutine waiting for
    // ring space lets the uploads that hold the space make progress first.
    struct WaitForUpload
    {
        u64 value;

        bool await_ready() const noexcept
        {
            return false;
        }

        void await_suspend(std::coroutine_handle<> coroutine) const
        {
            s_upload_queue.waits.push_back({ value, coroutine });

            if (!s_upload_queue.polling)
            {
                s_upload_queue.polling = true;
                JobSystem::Get().Schedule(Job{ PollUploads, nullptr }, JobLane::Main);
            }
        }

        void await_resume() const
        {
            RetireUploads();
        }
    };

    // Takes a block of the upload ring. While the uploads in flight hold the space,
    // it waits for the newest of them, so the ring frees up as the GPU finishes
    // instead of the main thread waiting on it.
    Task<Upload*> AllocateUpload(u64 size)
    {
        ensure(size <= UploadRingCapacity);

        while (true)
        {
            u64 start = (s_upload_queue.head + UploadAlignment - 1) & ~(UploadAlignment - 1);

            // A block never wraps around the end of the ring, so one that would
            // starts the next lap instead.
            if (start % UploadRingCapacity + size > UploadRingCapacity)
            {
                start += UploadRingCapacity - start % UploadRingCapacity;
            }

            if (start + size - s_upload_queue.tail <= UploadRingCapacity)
            {
                s_upload_queue.head = start + size;

                Upload& upload = s_upload_queue.uploads.emplace_back();
                upload.offset = start % UploadRingCapacity;
                upload.end = s_upload_queue.head;

                co_return &upload;
            }

            co_await WaitForUpload{ s_upload_queue.last_value };
        }
    }

    // Records the uploads waiting for it into one command list of the transfer queue
    // and submits them together. It runs in the next pump of the main thread, so the
    // uploads that reach the main thread before then share the list, and Begin
    // through Submit run within one frame, which picks the command buffer the list
    // records into.
    Task<void> FlushUploads()
    {
        const u64 value = s_upload_queue.last_value + 1;

        // The list was last submitted by the batch UploadCommandListCount values
        // before. Waiting resumes in a later pump even when that batch is done, so
        // the wait is skipped then. The uploads that reach the main thread
        // meanwhile join this batch.
        if (value > UploadCommandListCount && s_upload_queue.fence->GetCompletedValue() < value - UploadCommandListCount)
        {
            co_await WaitForUpload{ value - UploadCommandListCount };
        }

        // The uploads are taken before any of them resumes, so the next one to reach
        // the main thread posts the next flush.
        const std::vector<std::coroutine_handle<>> recorders = std::exchange(s_upload_queue.recorders, {});
        RHI::GPUCommandList* command_list = s_upload_queue.command_lists[value % UploadCommandListCount].get();

        s_upload_queue.last_value = value;
        command_list->Begin();

        // Each records its copies and suspends waiting for the value, which the GPU
        // signals once it has run the list.
        for (std::coroutine_handle<> recorder : recorders)
        {
            recorder.resume();
        }

        command_list->End();

        RHI::GetRHI()->Submit(command_list, s_upload_queue.fence.get(), value);
    }

    // Suspends an upload until a flush records it, and resumes it with the command
    // list to record its copies into. The upload awaits the GPU right after
    // recording, without suspending in between, so the flush submits its copies.
    struct RecordUpload
    {
        Upload& upload;

        bool await_ready() const noexcept
        {
            return false;
        }

        void await_suspend(std::coroutine_handle<> coroutine) const
        {
            // The first upload of a batch spawns the flush that records it.
            if (s_upload_queue.recorders.empty())
            {
                Spawn(FlushUploads(), JobLane::Main);
            }

            s_upload_queue.recorders.push_back(coroutine);
        }

        RHI::GPUCommandList* await_resume() const
        {
            upload.value = s_upload_queue.last_value;

            return s_upload_queue.command_lists[upload.value % UploadCommandListCount].get();
        }
    };

    // The image format the texels of a bitmap upload into as they are.
    RHI::GPUFormat GetBitmapGPUFormat(BitmapFormat format)
    {
        switch (format)
        {
            case BitmapFormat::RGBA8:   return RHI::GPUFormat::RGBA8_UNORM;
            case BitmapFormat::BC5:     return RHI::GPUFormat::BC5_UNORM;
            case BitmapFormat::BC7:     return RHI::GPUFormat::BC7_UNORM;
        }

        return RHI::GPUFormat::Unknown;
    }

    // The texture of a bitmap, with room for its mips. Its image is UNORM and, where
    // the format has one, also has an sRGB view, so the material that samples it
    // picks how its texels are read.
    Texture2D CreateBitmapTexture(const Bitmap& bitmap)
    {
        RHI::GPUTextureDesc desc = RHI::GPUTextureDesc::Texture2D(
            GetBitmapGPUFormat(bitmap.format),
            bitmap.width,
            bitmap.height,
            RHI::GPUTextureFlag::TransferDst | RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::SRGBView,
            bitmap.mip_count);
        desc.pool = s_memory_pools.textures.get();

        Texture2D texture;
        texture.image.reset(RHI::GetRHI()->CreateTexture(desc));
        texture.image->SetDebugName("Texture2D");

        RHI::GPUSamplerDesc sampler_desc = RHI::GPUSamplerDesc::LinearRepeat();
        sampler_desc.maxLod = static_cast<float>(bitmap.mip_count);
        sampler_desc.maxAnisotropy = MaxAnisotropy;
        sampler_desc.anisotropyEnable = true;
        texture.sampler.reset(RHI::GetRHI()->CreateSampler(sampler_desc));

        return texture;
    }

    RHI::GPUShaderStageFlag::Bits GetShaderStageFlag(ShaderStage stage)
    {
        switch (stage)
        {
            case ShaderStage::Vertex:   return RHI::GPUShaderStageFlag::Vertex;
            case ShaderStage::Fragment: return RHI::GPUShaderStageFlag::Fragment;
            case ShaderStage::Compute:  return RHI::GPUShaderStageFlag::Compute;
        }

        return RHI::GPUShaderStageFlag::None;
    }

    const RHI::GPUShader* FindShader(u64 id)
    {
        const auto existing = s_shaders.find(id);

        return existing != s_shaders.end() ? existing->second.get() : nullptr;
    }

    std::unique_ptr<RHI::GPUGraphicsPipeline> BuildGraphicsPipeline(const GraphicsPipelineKey& key, const RHI::GPUShader& vertex_shader, const RHI::GPUShader& fragment_shader)
    {
        RHI::GPUGraphicsPipelineDesc desc;
        desc.vertex_shader = &vertex_shader;
        desc.fragment_shader = &fragment_shader;
        desc.topology = key.line_list ? RHI::GPUPrimitiveTopology::LineList : RHI::GPUPrimitiveTopology::TriangleList;
        desc.polygon_mode = key.line_list || key.wireframe ? RHI::GPUPolygonMode::Line : RHI::GPUPolygonMode::Fill;
        desc.cull_mode = key.cull;
        desc.front_face = RHI::GPUFrontFace::Clockwise;
        memcpy(desc.color_formats, key.color_formats, sizeof(desc.color_formats));
        desc.color_format_count = key.color_format_count;
        desc.depth_format = key.depth_format;
        desc.depth_compare_op = key.compare_op;
        desc.depth_test_enable = key.depth_test;
        desc.depth_write_enable = key.depth_write;
        desc.blend_enable = key.blend != BlendMode::Opaque;

        if (key.blend == BlendMode::Alpha)
        {
            desc.src_blend_factor_color = RHI::GPUBlendFactor::SrcAlpha;
            desc.dst_blend_factor_color = RHI::GPUBlendFactor::OneMinusSrcAlpha;
            desc.src_blend_factor_alpha = RHI::GPUBlendFactor::One;
            desc.dst_blend_factor_alpha = RHI::GPUBlendFactor::Zero;
        }
        else if (key.blend == BlendMode::Additive)
        {
            desc.src_blend_factor_color = RHI::GPUBlendFactor::One;
            desc.dst_blend_factor_color = RHI::GPUBlendFactor::One;
            desc.src_blend_factor_alpha = RHI::GPUBlendFactor::One;
            desc.dst_blend_factor_alpha = RHI::GPUBlendFactor::Zero;
        }

        return std::unique_ptr<RHI::GPUGraphicsPipeline>(RHI::GetRHI()->CreateGraphicsPipeline(desc));
    }

    std::unique_ptr<RHI::GPUComputePipeline> BuildComputePipeline(const RHI::GPUShader& shader)
    {
        RHI::GPUComputePipelineDesc desc;
        desc.computeShader = &shader;

        return std::unique_ptr<RHI::GPUComputePipeline>(RHI::GetRHI()->CreateComputePipeline(desc));
    }

    GraphicsPipeline CreateGraphicsPipeline(const GraphicsPipelineKey& key)
    {
        const RHI::GPUShader* vertex_shader = FindShader(key.vertex_shader);
        const RHI::GPUShader* fragment_shader = FindShader(key.fragment_shader);

        if (vertex_shader == nullptr || fragment_shader == nullptr)
        {
            return {};
        }

        return { BuildGraphicsPipeline(key, *vertex_shader, *fragment_shader) };
    }

    ComputePipeline CreateComputePipeline(u64 compute_shader)
    {
        const RHI::GPUShader* shader = FindShader(compute_shader);

        if (shader == nullptr)
        {
            return {};
        }

        return { BuildComputePipeline(*shader) };
    }

    void ApplyTextureUse(
        BarrierBatch<>& barriers,
        TextureResource& resource,
        RHI::GPUTextureLayout layout,
        ResourceUsage usage)
    {
        const bool needs_barrier =
            resource.current_layout != layout ||
            usage != ResourceUsage::Read ||
            resource.last_usage != ResourceUsage::Read;

        if (needs_barrier)
        {
            barriers.Add(GetTextureImage(resource), resource.current_layout, layout);
        }

        resource.current_layout = layout;
        resource.last_usage = usage;
    }
    void ApplyBufferUse(
        BarrierBatch<>& barriers,
        BufferResource& resource,
        RHI::GPUAccessType access,
        ResourceUsage usage)
    {
        const bool needs_barrier =
            resource.current_access != access ||
            usage != ResourceUsage::Read ||
            resource.last_usage != ResourceUsage::Read;

        if (needs_barrier)
        {
            barriers.Add(GetBufferData(resource), resource.current_access, access);
        }

        resource.current_access = access;
        resource.last_usage = usage;
    }

}

struct RenderGraphState
{
    explicit RenderGraphState(RHI::GPUCommandList* command_list)
        : command_list(command_list)
    {
    }

    ~RenderGraphState()
    {
        for (TextureResource& texture : textures)
        {
            ClearTextureResource(texture);
        }

        for (BufferResource& buffer : buffers)
        {
            ClearBufferResource(buffer);
        }
    }

    TextureResource* FindTexture(std::string_view name)
    {
        for (TextureResource& texture : textures)
        {
            if (texture.name == name)
            {
                return &texture;
            }
        }

        return nullptr;
    }

    BufferResource* FindBuffer(std::string_view name)
    {
        for (BufferResource& buffer : buffers)
        {
            if (buffer.name == name)
            {
                return &buffer;
            }
        }

        return nullptr;
    }

    RHI::GPUCommandList* command_list = nullptr;

    TextureHandle back_buffer;
    BufferHandle vertex_pool;
    BufferHandle index_pool;

    std::vector<TextureResource> textures;
    std::vector<BufferResource> buffers;
    std::vector<PassRecord> passes;
};

UploadBuffer& GetFrameUploadBuffer()
{
    return s_frame_upload.buffer;
}

u64 GetFrameCounter()
{
    return RHI::GetFrameCounter();
}

struct GraphicsAccess
{
    template <typename Context>
    static RHI::GPUCommandList* GetCommandList(Context& context)
    {
        return context.command_list;
    }

    template <typename Context>
    static RHI::GPUBuffer* GetBuffer(Context& context, BufferHandle buffer)
    {
        return context.graph->ResolveBuffer(buffer);
    }
};

void DeferRelease(std::move_only_function<void()> release)
{
    // A call between two frames is counted with the next one, which is later than it has to be,
    // never earlier.
    s_deferred_releases.Add(RHI::GetFrameCounter(), std::move(release));
}

u64 QueueBufferUpload(RHI::GPUBuffer* buffer, u64 offset, std::span<const u8> bytes)
{
    if (bytes.size() > BufferUploadFrameCapacity)
    {
        Log::Error("[Graphics] A buffer upload of %llu bytes is larger than a frame copies\n", static_cast<unsigned long long>(bytes.size()));
        return 0;
    }

    return s_buffer_uploads.queue.Queue(buffer, offset, bytes);
}

bool CancelBufferUpload(u64 id)
{
    return s_buffer_uploads.queue.Cancel(id);
}

void CancelBufferUploads(RHI::GPUBuffer* buffer)
{
    s_buffer_uploads.queue.CancelAll(buffer);
}

void AddBufferUploadPass(BufferHandle buffer, u64 budget, std::vector<u64>& copied)
{
    ensure(s_frame.active, "A buffer upload pass outside a frame");

    if (!s_frame.active)
    {
        return;
    }

    RenderGraph& graph = *s_frame.graph;
    RHI::GPUBuffer* target = graph.ResolveBuffer(buffer);

    static std::vector<BufferUploadQueue::Upload> s_taken;
    s_taken.clear();

    const u64 room = BufferUploadFrameCapacity - s_buffer_uploads.used;
    s_buffer_uploads.queue.Take(target, (std::min)(budget, room), s_taken);

    if (s_taken.empty())
    {
        return;
    }

    const u32 slot = RHI::GetCurrentFrame();

    if (!s_buffer_uploads.staging[slot])
    {
        RHI::GPUBufferDesc desc = RHI::GPUBufferDesc::UploadBuffer(BufferUploadFrameCapacity);
        desc.pool = s_memory_pools.upload.get();

        s_buffer_uploads.staging[slot].reset(RHI::GetRHI()->CreateBuffer(desc));
        s_buffer_uploads.staging[slot]->SetDebugName("Buffer Upload Staging");
        s_buffer_uploads.staging_data[slot] = static_cast<u8*>(s_buffer_uploads.staging[slot]->Lock());
    }

    struct Copy
    {
        u64 source;
        u64 target;
        u64 size;
    };

    std::vector<Copy> copies;
    copies.reserve(s_taken.size());

    for (const BufferUploadQueue::Upload& upload : s_taken)
    {
        copied.push_back(upload.id);

        if (upload.bytes.empty())
        {
            continue;
        }

        std::memcpy(s_buffer_uploads.staging_data[slot] + s_buffer_uploads.used, upload.bytes.data(), upload.bytes.size());
        copies.push_back({ s_buffer_uploads.used, upload.offset, upload.bytes.size() });
        s_buffer_uploads.used += upload.bytes.size();
    }

    if (copies.empty())
    {
        return;
    }

    const BufferUse use = { buffer, RHI::GPUAccessType::TransferDst, ResourceUsage::Write };

    // The copies are made even when nothing reads the buffer in this frame, as they are only
    // taken once.
    PassDesc desc;
    desc.info = { "BufferUpload", true };
    desc.buffers = std::span<const BufferUse>(&use, 1);

    graph.AddCopyPass(desc, [staging = s_buffer_uploads.staging[slot].get(), copies = std::move(copies), buffer](CopyPassContext& context)
    {
        for (const Copy& copy : copies)
        {
            GraphicsAccess::GetCommandList(context)->CopyBufferToBuffer(staging, GraphicsAccess::GetBuffer(context, buffer), copy.size, copy.source, copy.target);
        }
    });
}

void DrawList::Clear()
{
    entries.clear();
    references.clear();
}

void DrawList::Reserve(u32 draw_count)
{
    entries.reserve(draw_count);
    references.reserve(static_cast<size_t>(draw_count) * MaxUserBufferEntries);
}

void DrawList::Add(const DrawCommand& command)
{
    Entry entry;
    entry.command = command;
    entry.reference_offset = static_cast<u32>(references.size());
    entry.reference_count = 0;
    entries.push_back(entry);
}

void DrawList::Add(const DrawCommand& command, const UserBuffer& user_buffer)
{
    ensure(user_buffer.references.size() <= MaxUserBufferEntries);

    Entry entry;
    entry.command = command;
    entry.reference_offset = static_cast<u32>(references.size());
    entry.reference_count = static_cast<u32>(user_buffer.references.size());

    entries.push_back(entry);
    references.insert(references.end(), user_buffer.references.begin(), user_buffer.references.end());
}

u32 DrawList::GetDrawCount() const
{
    return static_cast<u32>(entries.size());
}

bool DrawList::IsEmpty() const
{
    return entries.empty();
}

RenderPassContext::RenderPassContext(
    RenderGraph& graph,
    RHI::GPUCommandList& command_list,
    DrawList& draw_list)
    : graph(&graph)
    , command_list(&command_list)
    , draw_list(&draw_list)
{
}

DrawList& RenderPassContext::GetDrawList()
{
    return *draw_list;
}

ShaderBufferReference RenderPassContext::GetReference(BufferHandle buffer, u64 offset) const
{
    return graph->ResolveReference(buffer, offset);
}

const Texture2D& RenderPassContext::GetTexture(TextureHandle texture) const
{
    return graph->ResolveTexture(texture);
}

ComputePassContext::ComputePassContext(
    RenderGraph& graph,
    RHI::GPUCommandList& command_list)
    : graph(&graph)
    , command_list(&command_list)
{
}

void ComputePassContext::Dispatch(
    const DispatchCommand& command,
    const UserBuffer& user_buffer)
{
    ensure(user_buffer.references.size() <= MaxUserBufferEntries);

    if (!command.pipeline.IsValid())
    {
        return;
    }

    command_list->SetComputePipeline(command.pipeline.pipeline);

    if (!user_buffer.references.empty())
    {
        command_list->SetPushConstants(
            user_buffer.references.data(),
            static_cast<u32>(user_buffer.references.size() * sizeof(ShaderBufferReference)));
    }

    command_list->Dispatch(
        command.group_count_x,
        command.group_count_y,
        command.group_count_z);
}

ShaderBufferReference ComputePassContext::GetReference(BufferHandle buffer, u64 offset) const
{
    return graph->ResolveReference(buffer, offset);
}

const Texture2D& ComputePassContext::GetTexture(TextureHandle texture) const
{
    return graph->ResolveTexture(texture);
}

CopyPassContext::CopyPassContext(
    RenderGraph& graph,
    RHI::GPUCommandList& command_list)
    : graph(&graph)
    , command_list(&command_list)
{
}

void CopyPassContext::FillBuffer(BufferHandle buffer, u64 offset, u64 size, u32 value)
{
    ensure((offset & 3) == 0 && (size & 3) == 0);

    command_list->FillBuffer(graph->ResolveBuffer(buffer), size, offset, value);
}

void CopyPassContext::CopyBuffer(BufferHandle source, BufferHandle target, u64 size, u64 source_offset, u64 target_offset)
{
    command_list->CopyBufferToBuffer(graph->ResolveBuffer(source), graph->ResolveBuffer(target), size, source_offset, target_offset);
}

RenderGraph& RenderGraph::Get()
{
    return *s_frame.graph;
}

RenderGraph::RenderGraph(RHI::GPUCommandList* command_list)
    : state(std::make_unique<RenderGraphState>(command_list))
{
}

RenderGraph::~RenderGraph() = default;

void RenderGraph::Reset()
{
    state->passes.clear();
    state->back_buffer = {};
    state->vertex_pool = {};
    state->index_pool = {};

    for (TextureResource& texture : state->textures)
    {
        texture.used = false;
    }

    for (BufferResource& buffer : state->buffers)
    {
        buffer.used = false;
    }
}

TextureHandle RenderGraph::CreateTexture(
    std::string_view name,
    const RHI::GPUTextureDesc& texture_desc,
    const RHI::GPUSamplerDesc& sampler_desc)
{
    TextureResource* resource = state->FindTexture(name);

    if (resource != nullptr &&
        resource->owned_texture &&
        TextureDescMatches(resource->desc, texture_desc) &&
        SamplerDescMatches(resource->sampler_desc, sampler_desc))
    {
        return resource->handle;
    }

    const TextureHandle handle = resource != nullptr
        ? resource->handle
        : TextureHandle{ static_cast<u32>(state->textures.size()) };

    if (resource == nullptr)
    {
        TextureResource texture;
        texture.handle = handle;
        state->textures.push_back(std::move(texture));
        resource = &state->textures.back();
    }
    else
    {
        RHI::GetRHI()->WaitIdle();

        ClearTextureResource(*resource);
    }

    DescriptorRegistry& registry = GetDescriptorRegistry();

    const u32 texture_index = registry.transient_textures.Allocate();
    if (texture_index == InvalidResourceIndex)
    {
        return TextureHandle();
    }

    const u32 sampler_index = registry.transient_samplers.Allocate();
    if (sampler_index == InvalidResourceIndex)
    {
        registry.transient_textures.Release(texture_index);
        return TextureHandle();
    }

    std::vector<u32> rw_texture_indices;

    if (texture_desc.flags & RHI::GPUTextureFlag::UAV)
    {
        for (u32 mip = 0; mip < texture_desc.mip_level_count; ++mip)
        {
            const u32 rw_texture_index = registry.transient_rw_textures.Allocate();
            if (rw_texture_index == InvalidResourceIndex)
            {
                for (const u32 allocated_index : rw_texture_indices)
                {
                    registry.transient_rw_textures.Release(allocated_index);
                }

                registry.transient_samplers.Release(sampler_index);
                registry.transient_textures.Release(texture_index);
                return TextureHandle();
            }

            rw_texture_indices.push_back(rw_texture_index);
        }
    }

    RHI::GPUTextureDesc pooled_desc = texture_desc;
    pooled_desc.pool = s_memory_pools.render_graph.get();

    std::unique_ptr<Texture2D> texture = std::make_unique<Texture2D>();
    texture->image.reset(RHI::GetRHI()->CreateTexture(pooled_desc));
    texture->sampler.reset(RHI::GetRHI()->CreateSampler(sampler_desc));
    texture->texture_index = texture_index;
    texture->sampler_index = sampler_index;
    texture->rw_texture_indices = std::move(rw_texture_indices);

    RHI::GetRHI()->SetTexture(texture_index, texture->image.get());
    RHI::GetRHI()->SetSampler(sampler_index, texture->sampler.get());

    for (u32 mip = 0; mip < texture->rw_texture_indices.size(); ++mip)
    {
        RHI::GetRHI()->SetRWTexture(texture->rw_texture_indices[mip], texture->image.get(), mip);
    }

    resource->name = std::string(name);
    resource->owned_texture = std::move(texture);
    resource->external_texture = nullptr;
    resource->raw_texture = nullptr;
    resource->desc = texture_desc;
    resource->sampler_desc = sampler_desc;
    resource->initial_layout = RHI::GPUTextureLayout::Undefined;
    resource->final_layout = RHI::GPUTextureLayout::Undefined;
    resource->current_layout = RHI::GPUTextureLayout::Undefined;
    resource->last_usage = ResourceUsage::Read;
    resource->imported = false;
    resource->used = false;

    return handle;
}

BufferHandle RenderGraph::CreateBuffer(
    std::string_view name,
    const RHI::GPUBufferDesc& buffer_desc)
{
    BufferResource* resource = state->FindBuffer(name);

    if (resource != nullptr &&
        resource->owned_buffer &&
        BufferDescMatches(resource->desc, buffer_desc))
    {
        return resource->handle;
    }

    const BufferHandle handle = resource != nullptr
        ? resource->handle
        : BufferHandle{ static_cast<u32>(state->buffers.size()) };

    if (resource == nullptr)
    {
        BufferResource buffer;
        buffer.handle = handle;
        state->buffers.push_back(std::move(buffer));
        resource = &state->buffers.back();
    }
    else
    {
        RHI::GetRHI()->WaitIdle();

        ClearBufferResource(*resource);
    }

    const u32 buffer_index = GetDescriptorRegistry().transient_buffers.Allocate();
    if (buffer_index == InvalidResourceIndex)
    {
        return BufferHandle();
    }

    RHI::GPUBufferDesc pooled_desc = buffer_desc;
    pooled_desc.pool = s_memory_pools.render_graph.get();

    std::unique_ptr<RHI::GPUBuffer> buffer(RHI::GetRHI()->CreateBuffer(pooled_desc));
    RHI::GetRHI()->SetBuffer(buffer_index, buffer.get());

    resource->name = std::string(name);
    resource->owned_buffer = std::move(buffer);
    resource->external_buffer = nullptr;
    resource->desc = buffer_desc;
    resource->initial_access = RHI::GPUAccessType::Undefined;
    resource->final_access = RHI::GPUAccessType::Undefined;
    resource->current_access = RHI::GPUAccessType::Undefined;
    resource->last_usage = ResourceUsage::Read;
    resource->buffer_index = buffer_index;
    resource->imported = false;
    resource->used = false;

    return handle;
}

TextureHandle RenderGraph::ImportTexture(
    std::string_view name,
    Texture2D& texture,
    RHI::GPUTextureLayout initial_layout,
    RHI::GPUTextureLayout final_layout)
{
    TextureResource* resource = state->FindTexture(name);

    const TextureHandle handle = resource != nullptr
        ? resource->handle
        : TextureHandle{ static_cast<u32>(state->textures.size()) };

    if (resource == nullptr)
    {
        TextureResource texture_resource;
        texture_resource.handle = handle;
        state->textures.push_back(std::move(texture_resource));
        resource = &state->textures.back();
    }
    else
    {
        ClearTextureResource(*resource);
    }

    resource->name = std::string(name);
    resource->owned_texture.reset();
    resource->external_texture = &texture;
    resource->raw_texture = nullptr;
    resource->initial_layout = initial_layout;
    resource->final_layout = final_layout;
    resource->current_layout = initial_layout;
    resource->last_usage = ResourceUsage::Read;
    resource->imported = true;
    resource->used = false;

    return handle;
}

TextureHandle RenderGraph::ImportTexture(
    std::string_view name,
    RHI::GPUTexture* texture,
    RHI::GPUTextureLayout initial_layout,
    RHI::GPUTextureLayout final_layout)
{
    TextureResource* resource = state->FindTexture(name);

    const TextureHandle handle = resource != nullptr
        ? resource->handle
        : TextureHandle{ static_cast<u32>(state->textures.size()) };

    if (resource == nullptr)
    {
        TextureResource texture_resource;
        texture_resource.handle = handle;
        state->textures.push_back(std::move(texture_resource));
        resource = &state->textures.back();
    }
    else
    {
        ClearTextureResource(*resource);
    }

    resource->name = std::string(name);
    resource->owned_texture.reset();
    resource->external_texture = nullptr;
    resource->raw_texture = texture;
    resource->initial_layout = initial_layout;
    resource->final_layout = final_layout;
    resource->current_layout = initial_layout;
    resource->last_usage = ResourceUsage::Read;
    resource->imported = true;
    resource->used = false;

    return handle;
}

TextureHandle RenderGraph::GetBackBuffer()
{
    if (!state->back_buffer.IsValid())
    {
        state->back_buffer = ImportTexture(
            "BackBuffer",
            s_frame.swapchain->GetBackBufferTexture(),
            RHI::GPUTextureLayout::Undefined,
            RHI::GPUTextureLayout::Present);
    }

    return state->back_buffer;
}

BufferHandle RenderGraph::ImportBuffer(
    std::string_view name,
    RHI::GPUBuffer* buffer,
    RHI::GPUAccessType initial_access,
    RHI::GPUAccessType final_access)
{
    BufferResource* resource = state->FindBuffer(name);

    const BufferHandle handle = resource != nullptr
        ? resource->handle
        : BufferHandle{ static_cast<u32>(state->buffers.size()) };

    if (resource == nullptr)
    {
        BufferResource buffer_resource;
        buffer_resource.handle = handle;
        state->buffers.push_back(std::move(buffer_resource));
        resource = &state->buffers.back();
    }
    else
    {
        ClearBufferResource(*resource);
    }

    resource->name = std::string(name);
    resource->owned_buffer.reset();
    resource->external_buffer = buffer;
    resource->initial_access = initial_access;
    resource->final_access = final_access;
    resource->current_access = initial_access;
    resource->last_usage = ResourceUsage::Read;
    resource->buffer_index = InvalidResourceIndex;
    resource->imported = true;
    resource->used = false;

    return handle;
}

BufferHandle RenderGraph::ImportBuffer(
    std::string_view name,
    const BufferPoolBase& pool,
    RHI::GPUAccessType initial_access,
    RHI::GPUAccessType final_access)
{
    return ImportBuffer(name, pool.GetBuffer(), initial_access, final_access);
}

// The pools are written by the transfer queue, which the frame waits for, so they are General
// between frames.
BufferHandle RenderGraph::GetVertexPool()
{
    if (!state->vertex_pool.IsValid())
    {
        state->vertex_pool = ImportBuffer("VertexPool", s_vertex_pool, RHI::GPUAccessType::General, RHI::GPUAccessType::General);
    }

    return state->vertex_pool;
}

BufferHandle RenderGraph::GetIndexPool()
{
    if (!state->index_pool.IsValid())
    {
        state->index_pool = ImportBuffer("IndexPool", s_index_pool, RHI::GPUAccessType::General, RHI::GPUAccessType::General);
    }

    return state->index_pool;
}

void RenderGraph::AddRenderPass(
    const RenderPassDesc& desc,
    RenderPassCallback callback)
{
    PassRecord pass;
    pass.type = PassType::Render;
    pass.name = std::string(desc.info.name);
    pass.side_effect = desc.info.side_effect;
    pass.render_desc = desc;
    pass.render_desc.textures = std::span<const TextureUse>();
    pass.render_desc.buffers = std::span<const BufferUse>();
    pass.textures.assign(desc.textures.begin(), desc.textures.end());
    pass.buffers.assign(desc.buffers.begin(), desc.buffers.end());

    for (u32 index = 0; index < desc.color_attachment_count; ++index)
    {
        const ColorAttachment& attachment = desc.color_attachments[index];

        if (attachment.texture.IsValid())
        {
            pass.textures.push_back({
                attachment.texture,
                RHI::GPUTextureLayout::ColorAttachment,
                attachment.load_op == RHI::GPULoadOp::Load ? ResourceUsage::ReadWrite : ResourceUsage::Write
            });
        }
    }

    if (desc.depth_attachment.texture.IsValid())
    {
        pass.textures.push_back({
            desc.depth_attachment.texture,
            RHI::GPUTextureLayout::DepthAttachment,
            desc.depth_attachment.load_op == RHI::GPULoadOp::Load ? ResourceUsage::ReadWrite : ResourceUsage::Write
        });
    }

    pass.render_callback = std::move(callback);
    state->passes.push_back(std::move(pass));
}

void RenderGraph::AddComputePass(
    const PassDesc& desc,
    ComputePassCallback callback)
{
    PassRecord pass;
    pass.type = PassType::Compute;
    pass.name = std::string(desc.info.name);
    pass.side_effect = desc.info.side_effect;
    pass.textures.assign(desc.textures.begin(), desc.textures.end());
    pass.buffers.assign(desc.buffers.begin(), desc.buffers.end());
    pass.compute_callback = std::move(callback);
    state->passes.push_back(std::move(pass));
}

void RenderGraph::AddCopyPass(
    const PassDesc& desc,
    CopyPassCallback callback)
{
    PassRecord pass;
    pass.type = PassType::Copy;
    pass.name = std::string(desc.info.name);
    pass.side_effect = desc.info.side_effect;
    pass.textures.assign(desc.textures.begin(), desc.textures.end());
    pass.buffers.assign(desc.buffers.begin(), desc.buffers.end());
    pass.copy_callback = std::move(callback);
    state->passes.push_back(std::move(pass));
}

// Builds the bottom level structures of the meshes loaded since the last frame, one
// after the other in the scratch memory of the largest.
static void AddBottomLevelBuildPass(RenderGraph& graph)
{
    u64 scratch_size = 0;

    for (const u64 key : s_acceleration_structures.pending)
    {
        scratch_size = (std::max)(scratch_size, s_acceleration_structures.bottom_levels.at(key).scratch_size);
    }

    const BufferHandle scratch = graph.CreateBuffer("BLAS Scratch", RHI::GPUBufferDesc::DefaultBuffer(scratch_size, RHI::GPUBufferFlag::Storage));

    const BufferUse buffer_uses[] =
    {
        { scratch, RHI::GPUAccessType::AccelerationStructureBuild, ResourceUsage::Write }
    };

    PassDesc pass_desc;
    pass_desc.info = { "Build BLAS", true };
    pass_desc.buffers = buffer_uses;

    graph.AddComputePass(pass_desc, [scratch](ComputePassContext& context)
    {
        RHI::GPUCommandList* command_list = GraphicsAccess::GetCommandList(context);
        RHI::GPUBuffer* scratch_buffer = GraphicsAccess::GetBuffer(context, scratch);

        for (const u64 key : s_acceleration_structures.pending)
        {
            StructureStorage& bottom_level = s_acceleration_structures.bottom_levels.at(key);

            command_list->BuildAccelerationStructure(CreateBottomLevelBuilder(s_meshes.at(key)).get(), bottom_level.structure.get(), scratch_buffer);

            // The next build reuses the scratch memory, and the top level build and
            // the passes that trace read the structure.
            RHI::GPUBufferBarrier barriers[2];
            barriers[0].buffer = scratch_buffer;
            barriers[0].src_access = RHI::GPUAccessType::AccelerationStructureBuild;
            barriers[0].dst_access = RHI::GPUAccessType::AccelerationStructureBuild;
            barriers[1].buffer = bottom_level.buffer.get();
            barriers[1].src_access = RHI::GPUAccessType::AccelerationStructureBuild;
            barriers[1].dst_access = RHI::GPUAccessType::AccelerationStructureRead;

            command_list->Barrier(barriers, 2, nullptr, 0);
        }

        s_acceleration_structures.pending.clear();
    });
}

TopLevelAS RenderGraph::BuildTopLevelAS(std::span<const TopLevelInstance> instances)
{
    ensure(instances.size() <= MaxTopLevelInstances);

    if (!s_acceleration_structures.pending.empty())
    {
        AddBottomLevelBuildPass(*this);
    }

    const u64 instance_offset = static_cast<u64>(RHI::GetCurrentFrame()) * TopLevelInstanceSliceSize;
    u8* destination = static_cast<u8*>(s_acceleration_structures.instance_buffer->Lock()) + instance_offset;

    for (const TopLevelInstance& instance : instances)
    {
        RHI::GPUAccelerationStructureInstance native_instance;
        native_instance.custom_index = instance.custom_index;
        native_instance.blas = s_acceleration_structures.bottom_levels.at(instance.mesh).structure.get();

        // The matrix has its translation in the last row, and the native one in the
        // last column.
        memcpy(native_instance.transform, instance.transform.Transpose().Data, sizeof(native_instance.transform));

        RHI::GetRHI()->WriteAccelerationStructureInstance(destination, native_instance);
        destination += RHI::ACCELERATION_STRUCTURE_INSTANCE_SIZE;
    }

    s_acceleration_structures.instance_buffer->Unlock();

    const BufferHandle top_level = ImportBuffer("TLAS", s_acceleration_structures.top_level.buffer.get(), RHI::GPUAccessType::AccelerationStructureRead, RHI::GPUAccessType::AccelerationStructureRead);
    const BufferHandle scratch = CreateBuffer("TLAS Scratch", RHI::GPUBufferDesc::DefaultBuffer(s_acceleration_structures.top_level.scratch_size, RHI::GPUBufferFlag::Storage));

    const BufferUse buffer_uses[] =
    {
        { top_level, RHI::GPUAccessType::AccelerationStructureBuild, ResourceUsage::Write },
        { scratch, RHI::GPUAccessType::AccelerationStructureBuild, ResourceUsage::Write }
    };

    PassDesc pass_desc;
    pass_desc.info = { "Build TLAS", false };
    pass_desc.buffers = buffer_uses;

    const u32 instance_count = static_cast<u32>(instances.size());

    AddComputePass(pass_desc, [scratch, instance_offset, instance_count](ComputePassContext& context)
    {
        s_acceleration_structures.top_level_builder->SetInstances(s_acceleration_structures.instance_buffer.get(), instance_offset, instance_count);

        GraphicsAccess::GetCommandList(context)->BuildAccelerationStructure(s_acceleration_structures.top_level_builder.get(), s_acceleration_structures.top_level.structure.get(), GraphicsAccess::GetBuffer(context, scratch));
    });

    return { top_level, s_acceleration_structures.top_level_index };
}

void RenderGraph::Execute()
{
    for (TextureResource& texture : state->textures)
    {
        texture.used = false;

        if (texture.imported)
        {
            texture.current_layout = texture.initial_layout;
            texture.last_usage = ResourceUsage::Read;
        }
    }

    for (BufferResource& buffer : state->buffers)
    {
        buffer.used = false;

        if (buffer.imported)
        {
            buffer.current_access = buffer.initial_access;
            buffer.last_usage = ResourceUsage::Read;
        }
    }

    const u32 pass_count = static_cast<u32>(state->passes.size());

    std::vector<u32> texture_writers(state->textures.size(), InvalidResourceIndex);
    std::vector<u32> buffer_writers(state->buffers.size(), InvalidResourceIndex);
    std::vector<u8> live(pass_count, 0);

    for (u32 pass_index = 0; pass_index < pass_count; ++pass_index)
    {
        PassRecord& pass = state->passes[pass_index];

        pass.dependencies.clear();

        if (pass.side_effect)
        {
            live[pass_index] = 1;
        }

        for (const TextureUse& use : pass.textures)
        {
            TextureResource& resource = state->textures[use.texture.index];
            resource.used = true;

            const u32 writer = texture_writers[use.texture.index];

            if (use.usage != ResourceUsage::Write && writer != InvalidResourceIndex)
            {
                pass.dependencies.push_back(writer);
            }

            if (use.usage != ResourceUsage::Read)
            {
                texture_writers[use.texture.index] = pass_index;

                if (resource.imported)
                {
                    live[pass_index] = 1;
                }
            }
        }

        for (const BufferUse& use : pass.buffers)
        {
            BufferResource& resource = state->buffers[use.buffer.index];
            resource.used = true;

            const u32 writer = buffer_writers[use.buffer.index];

            if (use.usage != ResourceUsage::Write && writer != InvalidResourceIndex)
            {
                pass.dependencies.push_back(writer);
            }

            if (use.usage != ResourceUsage::Read)
            {
                buffer_writers[use.buffer.index] = pass_index;

                if (resource.imported)
                {
                    live[pass_index] = 1;
                }
            }
        }
    }

    for (u32 pass_index = pass_count; pass_index > 0; --pass_index)
    {
        const u32 index = pass_index - 1;

        if (live[index] == 0)
        {
            continue;
        }

        for (const u32 dependency : state->passes[index].dependencies)
        {
            live[dependency] = 1;
        }
    }

    for (u32 pass_index = 0; pass_index < pass_count; ++pass_index)
    {
        if (live[pass_index] == 0)
        {
            ADD_COUNTER_STAT(CulledPasses, 1);
            continue;
        }

        PassRecord& pass = state->passes[pass_index];

        switch (pass.type)
        {
            case PassType::Render:  ADD_COUNTER_STAT(RenderPasses, 1); break;
            case PassType::Compute: ADD_COUNTER_STAT(ComputePasses, 1); break;
            case PassType::Copy:    ADD_COUNTER_STAT(CopyPasses, 1); break;
        }

        const bool timed = StatGroup_GPU.IsEnabled();
        const u32 timing_begin = timed ? state->command_list->BeginTimelineQuery() : 0;

        state->command_list->BeginLabel(pass.name.c_str());

        BarrierBatch<> barriers;

        for (const TextureUse& use : pass.textures)
        {
            ApplyTextureUse(barriers, state->textures[use.texture.index], use.layout, use.usage);
        }

        for (const BufferUse& use : pass.buffers)
        {
            ApplyBufferUse(barriers, state->buffers[use.buffer.index], use.access, use.usage);
        }

        barriers.Submit(state->command_list);

        if (pass.type == PassType::Render)
        {
            std::array<RHI::GPUColorAttachment, RHI::MAX_COLOR_ATTACHMENT_COUNT> color_attachments = {};
            std::array<const RHI::GPUColorAttachment*, RHI::MAX_COLOR_ATTACHMENT_COUNT> color_attachment_ptrs = {};

            for (u32 index = 0; index < pass.render_desc.color_attachment_count; ++index)
            {
                const ColorAttachment& attachment = pass.render_desc.color_attachments[index];
                const TextureResource& resource = state->textures[attachment.texture.index];

                color_attachments[index] = {
                    GetTextureImage(resource),
                    attachment.clear_value,
                    attachment.load_op,
                    attachment.store_op
                };

                color_attachment_ptrs[index] = &color_attachments[index];
            }

            RHI::GPUDepthAttachment depth_attachment = {};

            if (pass.render_desc.depth_attachment.texture.IsValid())
            {
                const DepthAttachment& attachment = pass.render_desc.depth_attachment;
                const TextureResource& resource = state->textures[attachment.texture.index];

                depth_attachment.texture = GetTextureImage(resource);
                depth_attachment.clear_value = attachment.clear_value;
                depth_attachment.load_op = attachment.load_op;
                depth_attachment.store_op = attachment.store_op;
            }

            RHI::GPURenderPass render_pass = {};
            render_pass.color_attachment_count = pass.render_desc.color_attachment_count;

            for (u32 index = 0; index < pass.render_desc.color_attachment_count; ++index)
            {
                render_pass.color_attachments[index] = color_attachment_ptrs[index];
            }

            render_pass.depth_attachment =
                pass.render_desc.depth_attachment.texture.IsValid() ? &depth_attachment : nullptr;
            render_pass.render_width = pass.render_desc.width;
            render_pass.render_height = pass.render_desc.height;

            state->command_list->BeginRenderPass(&render_pass);
            state->command_list->SetViewport(
                0.0f,
                static_cast<float>(pass.render_desc.height),
                static_cast<float>(pass.render_desc.width),
                -static_cast<float>(pass.render_desc.height),
                0.0f,
                1.0f);
            state->command_list->SetScissor(0, 0, pass.render_desc.width, pass.render_desc.height);

            pass.draw_list.Clear();
            RenderPassContext context(*this, *state->command_list, pass.draw_list);
            pass.render_callback(context);

            const RHI::GPUGraphicsPipeline* bound_pipeline = nullptr;
            Vector4i bound_scissor(0, 0, static_cast<i32>(pass.render_desc.width), static_cast<i32>(pass.render_desc.height));
            const RHI::GPUBuffer* bound_index_buffer = nullptr;

            const auto declared = [&pass](BufferHandle buffer)
            {
                return std::ranges::any_of(pass.buffers, [buffer](const BufferUse& use) { return use.buffer == buffer; });
            };

            for (const DrawList::Entry& entry : pass.draw_list.entries)
            {
                const DrawCommand& command = entry.command;

                if (!command.pipeline.IsValid())
                {
                    continue;
                }

                ensure(!command.index_buffer.IsValid() || declared(command.index_buffer), "A draw's index buffer is one its pass declares");
                ensure(!command.indirect_buffer.IsValid() || (declared(command.indirect_buffer) && declared(command.count_buffer) && command.index_buffer.IsValid()), "An indirect draw is indexed, and its pass declares its buffers");

                if (command.pipeline.pipeline != bound_pipeline)
                {
                    state->command_list->SetGraphicsPipeline(command.pipeline.pipeline);
                    bound_pipeline = command.pipeline.pipeline;
                }

                const Vector4i scissor = command.scissor.z > 0
                    ? command.scissor
                    : Vector4i(0, 0, static_cast<i32>(pass.render_desc.width), static_cast<i32>(pass.render_desc.height));

                if (scissor.x != bound_scissor.x || scissor.y != bound_scissor.y || scissor.z != bound_scissor.z || scissor.w != bound_scissor.w)
                {
                    state->command_list->SetScissor(scissor.x, scissor.y, static_cast<u32>(scissor.z), static_cast<u32>(scissor.w));
                    bound_scissor = scissor;
                }

                if (entry.reference_count > 0)
                {
                    state->command_list->SetPushConstants(
                        pass.draw_list.references.data() + entry.reference_offset,
                        static_cast<u32>(entry.reference_count * sizeof(ShaderBufferReference)));
                }

                const RHI::GPUBuffer* index_buffer = command.index_buffer.IsValid() ? ResolveBuffer(command.index_buffer) : nullptr;

                if (index_buffer != nullptr && index_buffer != bound_index_buffer)
                {
                    state->command_list->SetIndexBuffer(index_buffer, 0);
                    bound_index_buffer = index_buffer;
                }

                if (command.indirect_buffer.IsValid())
                {
                    // The GPU sizes indirect draws, so only their call is counted here.
                    ADD_COUNTER_STAT(BatchDrawCalls, 1);

                    state->command_list->DrawIndexedIndirectCount(
                        ResolveBuffer(command.indirect_buffer),
                        command.indirect_offset,
                        ResolveBuffer(command.count_buffer),
                        command.count_offset,
                        command.max_draw_count);
                }
                else if (index_buffer != nullptr)
                {
                    ADD_COUNTER_STAT(DrawCalls, 1);
                    ADD_COUNTER_STAT(Instances, static_cast<i32>(command.instance_count));
                    ADD_COUNTER_STAT(Vertices, static_cast<i32>(command.index_count * command.instance_count));
                    ADD_COUNTER_STAT(Triangles, static_cast<i32>(command.index_count / 3 * command.instance_count));

                    state->command_list->DrawIndexed(
                        command.index_count,
                        command.instance_count,
                        command.first_index,
                        command.vertex_offset,
                        command.first_instance);
                }
                else
                {
                    ADD_COUNTER_STAT(DrawCalls, 1);
                    ADD_COUNTER_STAT(Instances, static_cast<i32>(command.instance_count));
                    ADD_COUNTER_STAT(Vertices, static_cast<i32>(command.vertex_count * command.instance_count));
                    ADD_COUNTER_STAT(Triangles, static_cast<i32>(command.vertex_count / 3 * command.instance_count));

                    state->command_list->Draw(
                        command.vertex_count,
                        command.instance_count,
                        command.first_vertex,
                        command.first_instance);
                }
            }

            state->command_list->EndRenderPass();
        }
        else if (pass.type == PassType::Compute)
        {
            ComputePassContext context(*this, *state->command_list);
            pass.compute_callback(context);
        }
        else
        {
            CopyPassContext context(*this, *state->command_list);
            pass.copy_callback(context);
        }

        state->command_list->EndLabel();

        if (timed)
        {
            GetFrameGPUTimings().push_back({ GetGPUStat(pass.name), timing_begin, state->command_list->EndTimelineQuery() });
        }
    }

    BarrierBatch<> final_barriers;

    for (TextureResource& texture : state->textures)
    {
        if (!texture.imported)
        {
            continue;
        }

        if (texture.current_layout != texture.final_layout)
        {
            final_barriers.Add(
                GetTextureImage(texture),
                texture.current_layout,
                texture.final_layout);
            texture.current_layout = texture.final_layout;
        }
    }

    for (BufferResource& resource : state->buffers)
    {
        if (!resource.imported)
        {
            continue;
        }

        if (resource.current_access != resource.final_access)
        {
            final_barriers.Add(
                GetBufferData(resource),
                resource.current_access,
                resource.final_access);
            resource.current_access = resource.final_access;
        }
    }

    final_barriers.Submit(state->command_list);
}

const Texture2D& RenderGraph::ResolveTexture(TextureHandle texture) const
{
    const TextureResource& resource = state->textures[texture.index];

    return resource.owned_texture ? *resource.owned_texture : *resource.external_texture;
}

RHI::GPUBuffer* RenderGraph::ResolveBuffer(BufferHandle buffer) const
{
    const BufferResource& resource = state->buffers[buffer.index];
    return GetBufferData(resource);
}

ShaderBufferReference RenderGraph::ResolveReference(BufferHandle buffer, u64 offset) const
{
    const BufferResource& resource = state->buffers[buffer.index];

    return MakeBufferReference({ GetBufferData(resource), RHI::GetDriver() == RHI::GPUDriver::Vulkan ? 0u : resource.buffer_index, static_cast<u32>(offset) });
}

static bool RegisterTexture2D(Texture2D* texture);
static void UnregisterTexture2D(Texture2D* texture);

// Replaces the thumbnail texture under the key with one of the size, which FindTexture
// finds from now on, and a compute pass writes through its RW slot. The texture it
// replaces goes once no frame in flight draws it. It is UNORM, and the UI reads it
// through its sRGB view, so a pass writes it encoded.
static Texture2D* CreateThumbnailTexture(u64 key, u32 width, u32 height)
{
    const auto existing = s_textures.find(key);

    if (existing != s_textures.end())
    {
        DeferRelease([texture = std::move(existing->second)]() mutable
        {
            UnregisterTexture2D(&texture);
        });

        s_textures.erase(existing);
    }

    RHI::GPUTextureDesc desc = RHI::GPUTextureDesc::Texture2D(
        RHI::GPUFormat::RGBA8_UNORM,
        width,
        height,
        RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::UAV | RHI::GPUTextureFlag::SRGBView);
    desc.pool = s_memory_pools.textures.get();

    Texture2D texture;
    texture.image.reset(RHI::GetRHI()->CreateTexture(desc));
    texture.image->SetDebugName("Thumbnail");
    texture.sampler.reset(RHI::GetRHI()->CreateSampler(RHI::GPUSamplerDesc::LinearClamp()));

    Texture2D& entry = s_textures.emplace(key, std::move(texture)).first->second;
    const u32 rw_texture_index = GetDescriptorRegistry().transient_rw_textures.Allocate();

    if (rw_texture_index != InvalidResourceIndex)
    {
        entry.rw_texture_indices.push_back(rw_texture_index);
        RHI::GetRHI()->SetRWTexture(rw_texture_index, entry.image.get(), 0);
    }

    if (rw_texture_index == InvalidResourceIndex || !RegisterTexture2D(&entry))
    {
        Log::Printf("[Graphics] No descriptor is free for a stat thumbnail\n");
        UnregisterTexture2D(&entry);
        s_textures.erase(key);

        return nullptr;
    }

    return &entry;
}

void SetBackBufferExtent(Vector2i extent)
{
    s_frame.target_extent = extent;
    s_frame.swapchain_stale = true;
}

// Graphics' own shaders, requested once the mount lists them. Asset shuts down first and
// unloads them, pinned or not, so they are never unpinned.
static constexpr u64 GraphicsShaderKeys[] = { FullscreenVertexShaderKey, StatThumbnailShaderKey };
static bool s_shaders_requested[std::size(GraphicsShaderKeys)] = {};

static void RequestGraphicsShaders()
{
    for (size_t index = 0; index < std::size(GraphicsShaderKeys); ++index)
    {
        if (!s_shaders_requested[index] && AssetManager::Get().Exists(GraphicsShaderKeys[index]))
        {
            AssetManager::Get().Pin(GraphicsShaderKeys[index]);
            AssetManager::Get().LoadInBackground(GraphicsShaderKeys[index]);
            s_shaders_requested[index] = true;
        }
    }
}

bool BeginFrame()
{
    RequestGraphicsShaders();

    if (s_frame.swapchain_stale)
    {
        // A minimized window, or an extent of zero, has nothing to draw to. The swapchain
        // stays stale until it has, and the frame is skipped meanwhile.
        const Vector2i extent = s_frame.target_extent;
        if (extent.x == 0 || extent.y == 0)
        {
            return false;
        }

        s_frame.swapchain->ResizeBackBuffers(static_cast<u32>(extent.x), static_cast<u32>(extent.y));
        s_frame.swapchain_stale = false;
    }

    if (!s_frame.swapchain->AcquireNextBackBuffer())
    {
        s_frame.swapchain_stale = true;
        return false;
    }

    // AcquireNextBackBuffer retired the GPU consumers of this frame's slice.
    s_frame_upload.buffer.BeginFrame(RHI::GetCurrentFrame());
    RetireReadback();

    // That was the frame that last used this slot, CONCURRENT_FRAME_COUNT frames before this
    // one, and the frames before it are done too, so what they read can go, and the staging
    // buffer of the slot can be written again.
    const u64 frame = RHI::GetFrameCounter();

    if (frame >= RHI::CONCURRENT_FRAME_COUNT)
    {
        s_deferred_releases.RunUntil(frame - RHI::CONCURRENT_FRAME_COUNT);
    }

    s_buffer_uploads.used = 0;

    std::vector<GPUTiming>& timings = GetFrameGPUTimings();

    if (!timings.empty())
    {
        double timestamps[RHI::MAX_TIMESTAMP_COUNT];
        RHI::GetRHI()->GetTimestampResults(timestamps, RHI::MAX_TIMESTAMP_COUNT);

        for (const GPUTiming& timing : timings)
        {
            timing.stat->Add(Timespan(static_cast<u64>((timestamps[timing.end] - timestamps[timing.begin]) * TICK_MS)));
        }

        timings.clear();
    }

    s_frame.command_list->Begin();
    s_frame.command_list->BeginTimelineQuery();
    s_frame.command_list->BeginPipelineQuery();

    s_frame.graph->Reset();
    s_frame.active = true;

    return true;
}

static void AddStatImagePasses(RenderGraphState& state);

// Adds the read-back the C bridge asked for after the passes of the frame.
static void AddRequestedReadback(RenderGraphState& state)
{
    if (!s_readback.requested)
    {
        return;
    }

    s_readback.requested = false;

    if (s_readback.slots[RHI::GetCurrentFrame()].pending)
    {
        Log::Printf("[Graphics] The frame reads back a texture already\n");
        return;
    }

    if (s_readback.requested_back_buffer)
    {
        const Vector2i size = s_frame.swapchain->GetBackBufferSize();

        RequestReadback(s_frame.graph->GetBackBuffer(), RHI::GPUTextureDesc::Texture2D(
            BackBufferFormat,
            static_cast<u32>(size.x),
            static_cast<u32>(size.y),
            RHI::GPUTextureFlag::RenderTarget | RHI::GPUTextureFlag::TransferSrc));
        return;
    }

    const TextureResource* texture = state.FindTexture(s_readback.requested_texture);

    if (texture == nullptr || !texture->owned_texture || !(texture->desc.flags & RHI::GPUTextureFlag::TransferSrc))
    {
        Log::Printf("[Graphics] The frame created no texture %s to read back\n", s_readback.requested_texture.c_str());
        return;
    }

    RequestReadback(texture->handle, texture->desc);
}

bool EndFrame()
{
    if (!s_frame.active)
    {
        return false;
    }

    // The frame time is the interval between this frame's end and the last one, which
    // includes the wait for vsync. A stretch with the group off resets it, so the
    // frame that follows does not report that stretch.
    static u64 last_end_ticks = 0;
    // FPS comes from the smoothed frame time, so a few very short frames cannot inflate it.
    static float smoothed_frame_ms = 0.0f;

    if (StatGroup_GPU.IsEnabled())
    {
        const u64 end_ticks = Clock::GetTicks();

        if (last_end_ticks != 0)
        {
            const float frame_ms = static_cast<float>(Clock::GetDelta(last_end_ticks, end_ticks).ToMilliseconds());

            SET_FLOAT_STAT(FrameTime, frame_ms);
            smoothed_frame_ms = smoothed_frame_ms == 0.0f ? frame_ms : smoothed_frame_ms + (frame_ms - smoothed_frame_ms) * 0.1f;
            SET_FLOAT_STAT(FPS, 1000.0f / smoothed_frame_ms);
        }

        last_end_ticks = end_ticks;
    }
    else
    {
        last_end_ticks = 0;
        smoothed_frame_ms = 0.0f;
    }

    SET_FLOAT_STAT(RenderGraphMemory, GetPoolMegabytes(s_memory_pools.render_graph.get()));
    SET_FLOAT_STAT(UploadMemory, GetPoolMegabytes(s_memory_pools.upload.get()));
    SET_FLOAT_STAT(GeometryMemory, GetPoolMegabytes(s_memory_pools.geometry.get()));
    SET_FLOAT_STAT(TextureMemory, GetPoolMegabytes(s_memory_pools.textures.get()));
    SET_FLOAT_STAT(AccelerationStructureMemory, GetPoolMegabytes(s_memory_pools.acceleration_structures.get()));

    // The frame draws what the transfer queue uploaded since the last one. Each
    // texture changes hands with the barrier its upload released it with, and the
    // frame waits for the newest upload's fence value, which the GPU has reached
    // already, so its reads see the copies.
    if (s_upload_queue.acquire_value != 0)
    {
        for (const RHI::GPUTextureBarrier& acquire : s_upload_queue.acquires)
        {
            s_frame.command_list->Barrier(acquire);
        }

        RHI::GetRHI()->Wait(RHI::GPUQueueFlag::Graphics, s_upload_queue.fence.get(), s_upload_queue.acquire_value);

        s_upload_queue.acquires.clear();
        s_upload_queue.acquire_value = 0;
    }

    s_frame.graph->GetBackBuffer();
    AddRequestedReadback(*s_frame.graph->state);
    AddStatImagePasses(*s_frame.graph->state);
    s_frame.graph->Execute();


    const u32 frame_end = s_frame.command_list->EndTimelineQuery();

    if (StatGroup_GPU.IsEnabled())
    {
        GetFrameGPUTimings().push_back({ GetGPUStat("Frame"), 0, frame_end });
    }

    s_frame.command_list->EndPipelineQuery();
    s_frame.command_list->End();

    // Pass callbacks may have built user buffers while recording the graph.
    // Submit their copies first on the same queue, outside every render pass.
    if (s_frame_upload.buffer.HasPendingCopies())
    {
        s_frame_upload.command_list->Begin();
        s_frame_upload.buffer.Flush(s_frame_upload.command_list.get());
        s_frame_upload.command_list->End();
        RHI::GetRHI()->Submit(s_frame_upload.command_list.get(), s_frame_upload.fence.get(), ++s_frame_upload.value);
    }
    else
    {
        s_frame_upload.buffer.Flush();
    }

    RHI::GetRHI()->Submit(s_frame.command_list, s_frame.swapchain);

    s_frame.active = false;

    const bool presented = s_frame.swapchain->PresentBackBuffer();
    if (!presented)
    {
        s_frame.swapchain_stale = true;
    }

    return presented;
}

void RequestReadback(TextureHandle texture, const RHI::GPUTextureDesc& desc)
{
    ensure(s_frame.active);
    ensure(desc.flags & RHI::GPUTextureFlag::TransferSrc);

    ReadbackSlot& slot = s_readback.slots[RHI::GetCurrentFrame()];

    // The slot holds one copy, so a frame requests one.
    ensure(!slot.pending);

    slot.footprint = RHI::GetRHI()->GetTextureCopyFootprint(desc, 0, 0);

    // The GPU finished with the buffer of the slot when BeginFrame acquired it.
    if (slot.buffer_size < slot.footprint.size)
    {
        slot.buffer.reset(RHI::GetRHI()->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(slot.footprint.size)));
        slot.buffer->SetDebugName("Readback");
        slot.buffer_size = slot.footprint.size;
    }

    slot.readback.width = desc.width;
    slot.readback.height = desc.height;
    slot.readback.format = desc.format;
    slot.readback.frame = RHI::GetFrameCounter();
    slot.pending = true;

    RenderGraph& graph = *s_frame.graph;

    const BufferHandle buffer = graph.ImportBuffer(
        "Readback",
        slot.buffer.get(),
        RHI::GPUAccessType::TransferDst,
        RHI::GPUAccessType::TransferDst);

    const TextureUse texture_use{ texture, RHI::GPUTextureLayout::TransferSrc, ResourceUsage::Read };
    const BufferUse buffer_use{ buffer, RHI::GPUAccessType::TransferDst, ResourceUsage::Write };

    PassDesc pass_desc;
    pass_desc.info = { "Readback", true };
    pass_desc.textures = { &texture_use, 1 };
    pass_desc.buffers = { &buffer_use, 1 };

    // Imported back buffers are raw images, which the pass context does not resolve.
    RHI::GPUTexture* image = GetTextureImage(graph.state->textures[texture.index]);

    graph.AddCopyPass(pass_desc, [image, buffer, width = desc.width, height = desc.height](CopyPassContext& context)
    {
        GraphicsAccess::GetCommandList(context)->CopyTextureToBuffer(image, width, height, 0, 0, GraphicsAccess::GetBuffer(context, buffer), 0);
    });
}

// Draws the thumbnails of the images of the image array stats shown, which the frame
// created, after every pass, so an overlay shows them from the next frame on. Each is a
// compute pass of StatThumbnail.comp.hlsl, which the game cooks from the Rocket mount.
static void AddStatImagePasses(RenderGraphState& state)
{
    RenderGraph& graph = *s_frame.graph;

    for (StatBase* stat : Stats::GetStats())
    {
        if (stat->GetType() != StatType::ImageArray || !stat->GetGroup().IsEnabled())
        {
            continue;
        }

        if (!s_shaders.contains(StatThumbnailShaderKey))
        {
            static bool reported = false;

            if (!reported)
            {
                Log::Printf("[Graphics] Rocket/Shaders/StatThumbnail.comp is not loaded, so no image stat is drawn\n");
                reported = true;
            }

            return;
        }

        const ComputePipelineHandle pipeline = GetComputePipeline(StatThumbnailShaderKey);

        if (!pipeline.IsValid())
        {
            return;
        }

        StatImageArray& images = static_cast<StatImageArray&>(*stat);

        for (u32 index = 0; index < images.GetImages().size(); ++index)
        {
            const StatImage& image = images.GetImages()[index];
            const TextureResource* source = state.FindTexture(image.texture);
            const TextureResource* mask = image.mask != nullptr ? state.FindTexture(image.mask) : nullptr;

            // A frame may leave a texture out, as when the pass that draws it is off. An
            // imported texture has no description to size the thumbnail by.
            if (source == nullptr || !source->owned_texture || !(source->desc.flags & RHI::GPUTextureFlag::SRV) || source->desc.sample_count != 1)
            {
                continue;
            }

            if (mask != nullptr && !mask->owned_texture)
            {
                mask = nullptr;
            }

            const u64 key = GetThumbnailKey(images, index);
            const auto [width, height] = GetThumbnailSize(source->desc.width, source->desc.height);

            const auto [size, inserted] = s_thumbnail_sizes.try_emplace(key);
            const bool fresh = inserted || size->second != std::pair(width, height);

            Texture2D* thumbnail = fresh ? CreateThumbnailTexture(key, width, height) : &s_textures.at(key);

            if (thumbnail == nullptr)
            {
                s_thumbnail_sizes.erase(size);
                continue;
            }

            size->second = { width, height };

            StatThumbnailParams params;
            params.source_index = source->owned_texture->texture_index;
            params.target_index = thumbnail->rw_texture_indices[0];
            params.view = static_cast<u32>(image.view);
            params.source_width = source->desc.width;
            params.source_height = source->desc.height;
            params.width = width;
            params.height = height;

            TextureUse texture_uses[3] = { { source->handle, RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read } };
            u32 texture_use_count = 1;

            if (mask != nullptr)
            {
                params.mask_index = mask->owned_texture->texture_index;
                params.mask_width = mask->desc.width;
                params.mask_height = mask->desc.height;

                texture_uses[texture_use_count++] = { mask->handle, RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read };
            }

            // The import may move the graph's textures, which source and mask point into.
            // A new texture has nothing to keep, and the pass writes all of it.
            const TextureHandle target = graph.ImportTexture(
                "StatThumbnail" + std::to_string(key),
                *thumbnail,
                fresh ? RHI::GPUTextureLayout::Undefined : RHI::GPUTextureLayout::ShaderReadOnly,
                RHI::GPUTextureLayout::ShaderReadOnly);

            texture_uses[texture_use_count++] = { target, RHI::GPUTextureLayout::General, ResourceUsage::Write };

            PassDesc pass_desc;
            pass_desc.info = { "StatThumbnail", true };
            pass_desc.textures = { texture_uses, texture_use_count };

            UserBufferBuilder builder;
            builder.Add(params);

            graph.AddComputePass(pass_desc, [pipeline, user_buffer = builder.Build(GetFrameUploadBuffer()), width, height](ComputePassContext& context)
            {
                context.Dispatch({ pipeline, GetGroupCount(width, 8), GetGroupCount(height, 8), 1 }, user_buffer);
            });

            images.SetThumbnail(index, { key, width, height });
        }
    }
}

bool GetLatestReadback(TextureReadback& readback)
{
    if (!s_readback.has_latest)
    {
        return false;
    }

    readback = s_readback.latest;

    return true;
}

BufferReadback::~BufferReadback()
{
    Reset();
}

void BufferReadback::Initialize(u64 readback_capacity, std::string_view readback_name)
{
    Reset();

    capacity = readback_capacity;
    name = std::string(readback_name);
}

void BufferReadback::Reset()
{
    for (Slot& slot : slots)
    {
        if (slot.buffer != nullptr)
        {
            DeferRelease([old = std::move(slot.buffer)]() {});
        }

        slot = {};
    }

    latest.clear();
    latest_frame = ~0ull;
    imported = {};
    imported_frame = ~0ull;
}

// The frame's slot comes round once the GPU has finished the frame that last copied into it.
void BufferReadback::Retire()
{
    Slot& slot = slots[RHI::GetCurrentFrame()];

    if (slot.size == 0 || slot.frame == RHI::GetFrameCounter())
    {
        return;
    }

    const u8* bytes = static_cast<const u8*>(slot.buffer->Lock());
    latest.assign(bytes, bytes + slot.size);
    slot.buffer->Unlock();

    latest_frame = slot.frame;
    slot.size = 0;
}

bool BufferReadback::Request(RenderGraph& graph, BufferHandle source, u64 source_offset, u64 size)
{
    ensure(capacity > 0, "A readback is initialized before it is requested");

    Retire();

    Slot& slot = slots[RHI::GetCurrentFrame()];
    const u64 frame = RHI::GetFrameCounter();

    if (slot.frame != frame)
    {
        slot.frame = frame;
        slot.size = 0;
    }

    if (slot.size + size > capacity)
    {
        return false;
    }

    if (slot.buffer == nullptr)
    {
        slot.buffer.reset(RHI::GetRHI()->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(capacity)));
    }

    // A graph imports a buffer once a frame, as importing it again clears what it knows of it.
    if (imported_frame != frame)
    {
        imported = graph.ImportBuffer(name, slot.buffer.get(), RHI::GPUAccessType::TransferDst, RHI::GPUAccessType::TransferDst);
        imported_frame = frame;
    }

    const BufferUse uses[] =
    {
        { source, RHI::GPUAccessType::TransferSrc, ResourceUsage::Read },
        { imported, RHI::GPUAccessType::TransferDst, ResourceUsage::Write }
    };

    PassDesc desc;
    desc.info = { name, true };
    desc.buffers = uses;

    graph.AddCopyPass(desc, [source, target = imported, source_offset, target_offset = slot.size, size](CopyPassContext& context)
    {
        context.CopyBuffer(source, target, size, source_offset, target_offset);
    });

    slot.size += size;

    return true;
}

std::span<const u8> BufferReadback::GetLatest(u64& frame)
{
    if (capacity > 0)
    {
        Retire();
    }

    frame = latest_frame;

    return latest;
}

static bool RegisterTexture2D(Texture2D* texture)
{
    if (texture->IsValid())
    {
        return true;
    }

    DescriptorRegistry& registry = GetDescriptorRegistry();

    const u32 texture_index = registry.persistent_textures.Allocate();
    if (texture_index == InvalidResourceIndex)
    {
        return false;
    }

    const u32 sampler_index = registry.persistent_samplers.Allocate();
    if (sampler_index == InvalidResourceIndex)
    {
        registry.persistent_textures.Release(texture_index);
        return false;
    }

    texture->texture_index = texture_index;
    texture->sampler_index = sampler_index;

    RHI::GetRHI()->SetTexture(texture_index, texture->image.get());
    RHI::GetRHI()->SetSampler(sampler_index, texture->sampler.get());

    return true;
}

static void UnregisterTexture2D(Texture2D* texture)
{
    DescriptorRegistry& registry = GetDescriptorRegistry();

    if (texture->texture_index != InvalidResourceIndex)
    {
        registry.persistent_textures.Release(texture->texture_index);
    }

    if (texture->sampler_index != InvalidResourceIndex)
    {
        registry.persistent_samplers.Release(texture->sampler_index);
    }

    // Only a stat thumbnail has RW slots.
    for (const u32 rw_texture_index : texture->rw_texture_indices)
    {
        registry.transient_rw_textures.Release(rw_texture_index);
    }

    texture->texture_index = InvalidResourceIndex;
    texture->sampler_index = InvalidResourceIndex;
    texture->rw_texture_indices.clear();
    texture->image.reset();
    texture->sampler.reset();
}

RHI::GPUSwapchain* GetSwapchain()
{
    return s_frame.swapchain;
}

Viewport GetViewport()
{
    return { s_frame.swapchain->GetBackBufferSize() };
}

GraphicsPipelineHandle GetPipeline(const GraphicsPipelineKey& key)
{
    auto existing = s_pipeline_cache.entries.find(key);
    if (existing == s_pipeline_cache.entries.end())
    {
        existing = s_pipeline_cache.entries.emplace(key, CreateGraphicsPipeline(key)).first;
    }

    GraphicsPipelineHandle handle;
    handle.pipeline = existing->second.pipeline.get();
    return handle;
}

ComputePipelineHandle GetComputePipeline(u64 compute_shader)
{
    auto existing = s_pipeline_cache.compute_entries.find(compute_shader);
    if (existing == s_pipeline_cache.compute_entries.end())
    {
        existing = s_pipeline_cache.compute_entries.emplace(compute_shader, CreateComputePipeline(compute_shader)).first;
    }

    ComputePipelineHandle handle;
    handle.pipeline = existing->second.pipeline.get();
    return handle;
}

void AddFullscreenPass(RenderGraph& graph, const FullscreenPassDesc& desc, FullscreenPassCallback fill)
{
    GraphicsPipelineKey key;
    key.vertex_shader = FullscreenVertexShaderKey;
    key.fragment_shader = desc.fragment_shader;
    key.cull = RHI::GPUCullMode::None;
    key.blend = desc.blend;
    key.depth_test = false;
    key.depth_write = false;
    key.color_formats[0] = desc.target_format;

    const GraphicsPipelineHandle pipeline = GetPipeline(key);

    RenderPassDesc pass;
    pass.info = desc.info;
    pass.width = desc.width;
    pass.height = desc.height;
    pass.color_attachments[0] = { desc.target, desc.load_op, RHI::GPUStoreOp::Store };
    pass.color_attachment_count = 1;
    pass.textures = desc.textures;
    pass.buffers = desc.buffers;

    graph.AddRenderPass(pass, [pipeline, fill = std::move(fill)](RenderPassContext& context) mutable
    {
        // The fill runs either way, as it may read what the pass made, as a texture view does.
        const UserBuffer push = fill(context);

        DrawCommand command;
        command.pipeline = pipeline;
        command.vertex_count = 3;

        context.GetDrawList().Add(command, push);
    });
}

// Creates the texture of the bitmap and takes the block of the ring its texels are
// written into before the upload ends.
static Task<TextureUpload> BeginTextureUpload(const Bitmap& bitmap)
{
    TextureUpload texture_upload;
    texture_upload.texture = CreateBitmapTexture(bitmap);
    texture_upload.upload = co_await AllocateUpload(bitmap.texels.size);
    texture_upload.texels = s_upload_queue.ring_data + texture_upload.upload->offset;

    co_return std::move(texture_upload);
}

// Copies the texels written into the block into the texture on the transfer
// queue. The task finishes once the GPU has the texture, which is only found under
// the key from then on.
static Task<bool> EndTextureUpload(u64 key, const Bitmap& bitmap, TextureUpload texture_upload)
{
    RHI::GPUTexture* image = texture_upload.texture.image.get();
    Upload* upload = texture_upload.upload;

    RHI::GPUCommandList* command_list = co_await RecordUpload{ *upload };
    command_list->Barrier(RHI::GPUTextureBarrier{ image, RHI::GPUTextureLayout::Undefined, RHI::GPUTextureLayout::TransferDst });

    // A block compressed mip is stored as whole 4x4 blocks of 16 bytes, which keeps
    // every mip as aligned in the ring as the blocks need.
    for (u32 mip = 0; mip < bitmap.mip_count; ++mip)
    {
        const u32 width = Math::Max(bitmap.width >> mip, 1u);
        const u32 height = Math::Max(bitmap.height >> mip, 1u);

        command_list->CopyBufferToTexture(s_upload_queue.ring_buffer.get(), upload->offset + GetBitmapMipOffset(bitmap, mip), image, width, height, mip, 0);
    }

    // The transfer queue releases the texture to the graphics queue, which
    // acquires it with the same barrier before the first frame that can draw it.
    const RHI::GPUTextureBarrier handover{ image, RHI::GPUTextureLayout::TransferDst, RHI::GPUTextureLayout::ShaderReadOnly, RHI::GPUQueueFlag::Transfer, RHI::GPUQueueFlag::Graphics };
    command_list->Barrier(handover);

    co_await WaitForUpload{ upload->value };

    s_upload_queue.acquires.push_back(handover);

    // The next frame waits for all the GPU has uploaded so far, which includes
    // this upload.
    s_upload_queue.acquire_value = s_upload_queue.fence->GetCompletedValue();

    // A texture already loaded under the key gives back its image and
    // descriptors before it is replaced, once the GPU is done reading it.
    UnloadTexture(key);

    Texture2D& entry = s_textures.emplace(key, std::move(texture_upload.texture)).first->second;

    co_return RegisterTexture2D(&entry);
}

Task<bool> CreateTexture(u64 key, Bitmap bitmap)
{
    bitmap.texels.size = bitmap.cpu_texels.size();

    TextureUpload texture_upload = co_await BeginTextureUpload(bitmap);
    memcpy(texture_upload.texels, bitmap.cpu_texels.data(), bitmap.cpu_texels.size());

    co_return co_await EndTextureUpload(key, bitmap, std::move(texture_upload));
}

void UnloadTexture(u64 key)
{
    const auto existing = s_textures.find(key);
    if (existing == s_textures.end())
    {
        return;
    }

    RHI::GetRHI()->WaitIdle();

    // A texture unloaded before a frame acquired it is never acquired.
    std::erase_if(s_upload_queue.acquires, [&existing](const RHI::GPUTextureBarrier& acquire)
    {
        return acquire.texture == existing->second.image.get();
    });

    UnregisterTexture2D(&existing->second);
    s_textures.erase(existing);
}

const Texture2D* FindTexture(u64 key)
{
    const auto existing = s_textures.find(key);

    return existing != s_textures.end() ? &existing->second : nullptr;
}

static Mesh AllocateMesh(const Mesh& mesh, u32 vertex_count, u32 index_count)
{
    Mesh resident;
    resident.submeshes = mesh.submeshes;
    resident.material_slots = mesh.material_slots;
    resident.aabb = mesh.aabb;
    resident.vertex_count = vertex_count;
    resident.index_count = index_count;
    resident.allocation.vertices = s_vertex_pool.Allocate(vertex_count);
    resident.allocation.indices = s_index_pool.Allocate(index_count);

    return resident;
}

// The block holds the vertices, then the indices.
static Task<void> UploadMesh(u64 key, Mesh mesh, Upload* upload)
{
    const u64 vertex_size = static_cast<u64>(mesh.vertex_count) * sizeof(Vertex);
    const u64 index_size = static_cast<u64>(mesh.index_count) * sizeof(u32);

    // The pools are shared by both queues, so the copies need no handover. The
    // frame waiting for the fence is what orders its draws after them.
    RHI::GPUCommandList* command_list = co_await RecordUpload{ *upload };
    command_list->CopyBufferToBuffer(s_upload_queue.ring_buffer.get(), s_vertex_pool.GetBuffer(), vertex_size, upload->offset, mesh.allocation.vertices.offset * sizeof(Vertex));
    command_list->CopyBufferToBuffer(s_upload_queue.ring_buffer.get(), s_index_pool.GetBuffer(), index_size, upload->offset + vertex_size, mesh.allocation.indices.offset * sizeof(u32));

    co_await WaitForUpload{ upload->value };

    // The next frame waits for all the GPU has uploaded so far, which includes
    // this upload.
    s_upload_queue.acquire_value = s_upload_queue.fence->GetCompletedValue();

    // A mesh already under the key gives back its ranges of the pools before it is replaced.
    DestroyMesh(key);

    s_meshes.emplace(key, std::move(mesh));

    if (RHI::GetRHI()->GetAdapater().raytracing_support)
    {
        CreateBottomLevel(key);
    }
}

Task<bool> CreateMesh(u64 key, Mesh mesh)
{
    if (mesh.vertices.empty() || mesh.faces.empty())
    {
        co_return false;
    }

    Mesh resident = AllocateMesh(mesh, static_cast<u32>(mesh.vertices.size()), static_cast<u32>(mesh.faces.size() * 3));

    const u64 vertex_size = static_cast<u64>(resident.vertex_count) * sizeof(Vertex);
    const u64 index_size = static_cast<u64>(resident.index_count) * sizeof(u32);

    Upload* upload = co_await AllocateUpload(vertex_size + index_size);
    memcpy(s_upload_queue.ring_data + upload->offset, mesh.vertices.data(), vertex_size);
    memcpy(s_upload_queue.ring_data + upload->offset + vertex_size, mesh.faces.data(), index_size);

    co_await UploadMesh(key, std::move(resident), upload);

    co_return true;
}

void DestroyMesh(u64 key)
{
    const auto existing = s_meshes.find(key);
    if (existing == s_meshes.end())
    {
        return;
    }

    RHI::GetRHI()->WaitIdle();

    s_acceleration_structures.bottom_levels.erase(key);
    std::erase(s_acceleration_structures.pending, key);

    s_vertex_pool.Free(existing->second.allocation.vertices);
    s_index_pool.Free(existing->second.allocation.indices);

    s_meshes.erase(existing);
}


void BufferPoolBase::Initialize(u64 item_stride, u64 capacity, const RHI::GPUBufferDesc& buffer_desc, std::string_view debug_name)
{
    ensure(buffer == nullptr, "The buffer pool %s is initialized already", name.c_str());
    ensure(item_stride > 0 && capacity > 0, "A buffer pool of %llu items of %llu bytes",
        static_cast<unsigned long long>(capacity), static_cast<unsigned long long>(item_stride));

    stride = item_stride;
    desc = buffer_desc;
    desc.size = capacity * stride;
    name = debug_name;

    buffer.reset(RHI::GetRHI()->CreateBuffer(desc));
    buffer->SetDebugName(name.c_str());
    blocks = BlockAllocator(capacity);
}

BlockAllocator::Block BufferPoolBase::Allocate(u64 count)
{
    BlockAllocator::Block block;

    if (count == 0 || buffer == nullptr)
    {
        return block;
    }

    if (!blocks.Allocate(count, block))
    {
        Grow(count);
        blocks.Allocate(count, block);
    }

    ensure(block.IsValid(), "The buffer pool %s has no room for %llu items", name.c_str(), static_cast<unsigned long long>(count));
    return block;
}

void BufferPoolBase::Free(const BlockAllocator::Block& block)
{
    if (block.IsValid())
    {
        blocks.Free(block);
    }
}

u64 BufferPoolBase::QueueUpload(const BlockAllocator::Block& block, u64 first, std::span<const u8> bytes)
{
    const bool fits = block.IsValid() && bytes.size() % stride == 0 && first + bytes.size() / stride <= block.size;

    ensure(fits, "A copy of %llu bytes from item %llu of a block of %llu items of %s",
        static_cast<unsigned long long>(bytes.size()), static_cast<unsigned long long>(first), static_cast<unsigned long long>(block.size), name.c_str());

    if (!fits)
    {
        return 0;
    }

    return QueueBufferUpload(buffer.get(), (block.offset + first) * stride, bytes);
}

void BufferPoolBase::Reset()
{
    if (buffer != nullptr)
    {
        s_buffer_uploads.queue.CancelAll(buffer.get());
    }

    // A frame in flight may still read the buffer, or wait for the fence of its last move.
    if (buffer != nullptr || fence != nullptr)
    {
        DeferRelease([old = std::move(buffer), old_fence = std::move(fence)]() {});
    }

    buffer.reset();
    fence.reset();
    fence_value = 0;
    blocks = BlockAllocator();
    desc = RHI::GPUBufferDesc();
    name.clear();
    stride = 0;
}

// The GPU is idle first, so nothing reads or writes the buffer meanwhile, and the graphics queue
// waits for the copy into the new one.
void BufferPoolBase::Grow(u64 count)
{
    const u64 capacity = blocks.GetCapacity();
    const u64 grown_capacity = (std::max)(capacity + capacity / 2, capacity + count);

    RHI::GetRHI()->WaitIdle();

    RHI::GPUBufferDesc grown_desc = desc;
    grown_desc.size = grown_capacity * stride;

    std::unique_ptr<RHI::GPUBuffer> grown(RHI::GetRHI()->CreateBuffer(grown_desc));
    grown->SetDebugName(name.c_str());

    if (fence == nullptr)
    {
        fence.reset(RHI::GetRHI()->CreateFence());
        fence->SetDebugName((name + " Fence").c_str());
    }

    std::unique_ptr<RHI::GPUCommandList> command_list(RHI::GetRHI()->CreateCommandList({ RHI::GPUQueueFlag::Transfer }));
    command_list->Begin();
    command_list->CopyBufferToBuffer(buffer.get(), grown.get(), capacity * stride, 0, 0);
    command_list->End();

    const u64 value = ++fence_value;
    RHI::GetRHI()->Submit(command_list.get(), fence.get(), value);
    fence->Wait(value);
    RHI::GetRHI()->Wait(RHI::GPUQueueFlag::Graphics, fence.get(), value);

    // The copies not made yet land in the new buffer, after the copy of the old one.
    s_buffer_uploads.queue.Move(buffer.get(), grown.get());

    buffer = std::move(grown);
    desc = grown_desc;
    blocks.Grow(grown_capacity);

    Log::Printf("[Graphics] %s grew from %llu to %llu\n", name.c_str(), static_cast<unsigned long long>(capacity), static_cast<unsigned long long>(grown_capacity));
}

void ShutdownGraphics()
{
    RHI::GetRHI()->WaitIdle();

    std::ranges::fill(s_shaders_requested, false);

    // No frame reads anything any more, and the releases may free resources of the pools,
    // which have to go before the pools do.
    s_deferred_releases.RunAll();
    s_buffer_uploads.queue.Clear();

    for (u32 slot = 0; slot < RHI::CONCURRENT_FRAME_COUNT; ++slot)
    {
        if (s_buffer_uploads.staging[slot])
        {
            s_buffer_uploads.staging[slot]->Unlock();
        }
    }

    s_buffer_uploads = BufferUploadState();

    if (s_frame.window != nullptr)
    {
        s_frame.window->on_window_resize_multicast.Remove(s_frame.resize_handle);
        s_frame.window->on_vsync_changed_multicast.Remove(s_frame.vsync_handle);
    }

    delete s_frame.graph;
    delete s_frame.command_list;
    delete s_frame.swapchain;
    GetDescriptorRegistry().persistent_buffers.Release(s_frame_upload.buffer.GetBufferSlice().index);
    s_frame_upload.buffer.Reset();
    s_frame_upload.command_list.reset();
    s_frame_upload.fence.reset();
    s_frame_upload.value = 0;
    s_upload_queue.ring_buffer->Unlock();

    s_readback = ReadbackState();
    s_thumbnail_sizes.clear();
    s_acceleration_structures = AccelerationStructures();
    s_meshes.clear();
    s_textures.clear();

    // The stats leave the registry here, while it is still alive.
    s_gpu_timings = {};
    s_gpu_stats.clear();

    s_frame = FrameState();
    s_upload_queue = UploadQueue();
    s_pipeline_cache = PipelineCache();
    s_shaders.clear();
    s_vertex_pool.Reset();
    s_index_pool.Reset();
    s_deferred_releases.RunAll();

    // Every resource in the pools is gone by now, which they have to be first.
    s_memory_pools = MemoryPools();
}

const Mesh* FindMesh(u64 key)
{
    const auto existing = s_meshes.find(key);

    return existing != s_meshes.end() ? &existing->second : nullptr;
}

Task<bool> Bitmap::OnLoaded(u64 id, Bitmap& bitmap, const BulkReader& bulk)
{
    // The texels are read from the file straight into the ring, or, for a bitmap
    // the CPU reads too, into the bitmap and copied from there.
    TextureUpload texture_upload = co_await BeginTextureUpload(bitmap);

    if (HasBitmapFlags(bitmap.flags, BitmapFlags::CpuReadable))
    {
        bitmap.cpu_texels.resize(bitmap.texels.size);
        co_await bulk.Read(bitmap.texels, bitmap.cpu_texels.data());
        memcpy(texture_upload.texels, bitmap.cpu_texels.data(), bitmap.cpu_texels.size());
    }
    else
    {
        co_await bulk.Read(bitmap.texels, texture_upload.texels);
    }

    const bool loaded = co_await EndTextureUpload(id, bitmap, std::move(texture_upload));

    if (loaded)
    {
        Log::Printf("[Asset] Loaded %s on the GPU\n", bulk.path.c_str());
    }

    co_return loaded;
}

void Bitmap::OnUnloaded(u64 id)
{
    UnloadTexture(id);
}

Task<bool> Mesh::OnLoaded(u64 id, Mesh& mesh, const BulkReader& bulk)
{
    Mesh resident = AllocateMesh(mesh, mesh.vertex_count, mesh.index_count);
    mesh.allocation = resident.allocation;

    Upload* upload = co_await AllocateUpload(mesh.geometry.size);
    co_await bulk.Read(mesh.geometry, s_upload_queue.ring_data + upload->offset);

    co_await UploadMesh(id, std::move(resident), upload);

    Log::Printf("[Asset] Loaded %s on the GPU\n", bulk.path.c_str());

    co_return true;
}

void Mesh::OnUnloaded(u64 id)
{
    DestroyMesh(id);
}

Task<bool> Font::OnLoaded(u64 id, Font& font, const BulkReader& bulk)
{
    // The loader moves the font into its own storage once this returns, so the
    // font is kept by value. A font loaded again is replaced where it lies.
    s_fonts.insert_or_assign(id, font);

    co_return true;
}

void Font::OnUnloaded(u64 id)
{
    s_fonts.erase(id);
}

const Font* FindFont(u64 key)
{
    const auto existing = s_fonts.find(key);

    return existing != s_fonts.end() ? &existing->second : nullptr;
}

Task<bool> Shader::OnLoaded(u64 id, Shader& shader, const BulkReader& bulk)
{
    const ShaderFormat supported = RHI::GetDriver() == RHI::GPUDriver::Direct3D12 ? ShaderFormat::DXIL : ShaderFormat::SPIRV;

    if (shader.format != supported)
    {
        Log::Error("[Graphics] %s holds %s, which the active RHI cannot consume\n", bulk.path.c_str(), shader.format == ShaderFormat::SPIRV ? "SPIR-V" : "DXIL");
        co_return false;
    }

    RHI::GPUShaderDesc desc;
    desc.bytecode = shader.bytecode.data();
    desc.bytecode_size = shader.bytecode.size();
    desc.stage_flag = GetShaderStageFlag(shader.stage);

    std::unique_ptr<RHI::GPUShader> created(RHI::GetRHI()->CreateShader(desc));

    if (created == nullptr)
    {
        Log::Error("[Graphics] Failed to create the shader of %s\n", bulk.path.c_str());
        co_return false;
    }

    const auto find_shader = [&](u64 shader_id) -> const RHI::GPUShader*
    {
        if (shader_id == id)
        {
            return created.get();
        }

        const auto existing = s_shaders.find(shader_id);

        return existing != s_shaders.end() ? existing->second.get() : nullptr;
    };

    std::vector<std::pair<GraphicsPipeline*, std::unique_ptr<RHI::GPUGraphicsPipeline>>> graphics_pipelines;
    std::vector<std::pair<ComputePipeline*, std::unique_ptr<RHI::GPUComputePipeline>>> compute_pipelines;

    for (auto& [key, entry] : s_pipeline_cache.entries)
    {
        if (key.vertex_shader != id && key.fragment_shader != id)
        {
            continue;
        }

        const RHI::GPUShader* vertex_shader = find_shader(key.vertex_shader);
        const RHI::GPUShader* fragment_shader = find_shader(key.fragment_shader);

        if (vertex_shader == nullptr || fragment_shader == nullptr)
        {
            continue;
        }

        std::unique_ptr<RHI::GPUGraphicsPipeline> pipeline = BuildGraphicsPipeline(key, *vertex_shader, *fragment_shader);

        if (pipeline == nullptr)
        {
            Log::Error("[Graphics] Failed to build a pipeline with the shader of %s\n", bulk.path.c_str());
            co_return false;
        }

        graphics_pipelines.emplace_back(&entry, std::move(pipeline));
    }

    const auto compute = s_pipeline_cache.compute_entries.find(id);

    if (compute != s_pipeline_cache.compute_entries.end())
    {
        std::unique_ptr<RHI::GPUComputePipeline> pipeline = BuildComputePipeline(*created);

        if (pipeline == nullptr)
        {
            Log::Error("[Graphics] Failed to build a pipeline with the shader of %s\n", bulk.path.c_str());
            co_return false;
        }

        compute_pipelines.emplace_back(&compute->second, std::move(pipeline));
    }

    for (auto& [entry, pipeline] : graphics_pipelines)
    {
        DeferRelease([old = std::move(entry->pipeline)]() {});
        entry->pipeline = std::move(pipeline);
    }

    for (auto& [entry, pipeline] : compute_pipelines)
    {
        DeferRelease([old = std::move(entry->pipeline)]() {});
        entry->pipeline = std::move(pipeline);
    }

    std::unique_ptr<RHI::GPUShader>& slot = s_shaders[id];

    if (slot != nullptr)
    {
        DeferRelease([old = std::move(slot)]() {});
    }

    slot = std::move(created);

    co_return true;
}

void Shader::OnUnloaded(u64 id)
{
    std::erase_if(s_pipeline_cache.entries, [id](auto& entry)
    {
        if (entry.first.vertex_shader != id && entry.first.fragment_shader != id)
        {
            return false;
        }

        DeferRelease([old = std::move(entry.second.pipeline)]() {});

        return true;
    });

    const auto compute = s_pipeline_cache.compute_entries.find(id);

    if (compute != s_pipeline_cache.compute_entries.end())
    {
        DeferRelease([old = std::move(compute->second.pipeline)]() {});
        s_pipeline_cache.compute_entries.erase(compute);
    }

    const auto shader = s_shaders.find(id);

    if (shader != s_shaders.end())
    {
        DeferRelease([old = std::move(shader->second)]() {});
        s_shaders.erase(shader);
    }
}

MulticastDelegate<void(RenderGraph&)> OnRecordFrame;

static void TickRenderFrame(float delta_time)
{
    if (!BeginFrame())
    {
        return;
    }

    OnRecordFrame.Broadcast(*s_frame.graph);
    EndFrame();
}

class GraphicsModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
        RHI::GPUSwapchainDesc swapchain_desc;
        swapchain_desc.backbuffer_count = RHI::CONCURRENT_FRAME_COUNT;
        swapchain_desc.backbuffer_format = BackBufferFormat;

        // The main window sets the extent of the back buffers, as it is resized. Without one,
        // the host sets it, as SetBackBufferExtent is the same call, and the frames are drawn
        // into back buffers of their own that the host reads back.
        s_frame.window = Application::Get().GetMainWindow();

        if (s_frame.window != nullptr)
        {
            SetBackBufferExtent(s_frame.window->GetFramebufferSize());

            // The window reports its size in screen coordinates, and the back buffers are
            // the size of its framebuffer, in pixels.
            s_frame.resize_handle = s_frame.window->on_window_resize_multicast.Add([](Vector2i size)
            {
                SetBackBufferExtent(s_frame.window->GetFramebufferSize());
            });

            // The swapchain is rebuilt with the new mode at the start of the next frame.
            s_frame.vsync_handle = s_frame.window->on_vsync_changed_multicast.Add([](EVSyncMode mode)
            {
                s_frame.swapchain->SetPresentMode(GetPresentMode(mode));
                s_frame.swapchain_stale = true;
            });

            swapchain_desc.present_mode = GetPresentMode(s_frame.window->GetVSyncMode());
            swapchain_desc.window_platform.hwnd = static_cast<HWND>(s_frame.window->GetNativeWindowHandle());
        }

        ensure(s_frame.target_extent.x > 0 && s_frame.target_extent.y > 0, "Without a window, SetBackBufferExtent gives the extent before the graphics module starts");

        swapchain_desc.backbuffer_width = static_cast<u32>(s_frame.target_extent.x);
        swapchain_desc.backbuffer_height = static_cast<u32>(s_frame.target_extent.y);

        // Made at the target extent, so it is not stale for having been given one.
        s_frame.swapchain = RHI::GetRHI()->CreateSwapchain(swapchain_desc);
        s_frame.swapchain_stale = false;
        s_frame.command_list = RHI::GetRHI()->CreateCommandList({ RHI::GPUQueueFlag::Graphics });
        s_frame.graph = new RenderGraph(s_frame.command_list);

        s_memory_pools.render_graph.reset(RHI::GetRHI()->CreateMemoryPool(RHI::GPUMemoryPoolDesc::Blocks(RHI::GPUHeapType::Default)));
        s_memory_pools.upload.reset(RHI::GetRHI()->CreateMemoryPool(RHI::GPUMemoryPoolDesc::Dedicated(RHI::GPUHeapType::Upload)));
        s_memory_pools.geometry.reset(RHI::GetRHI()->CreateMemoryPool(RHI::GPUMemoryPoolDesc::Dedicated(RHI::GPUHeapType::Default)));
        s_memory_pools.textures.reset(RHI::GetRHI()->CreateMemoryPool(RHI::GPUMemoryPoolDesc::Blocks(RHI::GPUHeapType::Default)));

        s_frame_upload.buffer.Initialize(UploadFrameCapacity, GetDescriptorRegistry().persistent_buffers.Allocate(), s_memory_pools.upload.get());
        if (RHI::GetDriver() == RHI::GPUDriver::Direct3D12)
        {
            s_frame_upload.command_list.reset(RHI::GetRHI()->CreateCommandList({ RHI::GPUQueueFlag::Graphics }));
            s_frame_upload.fence.reset(RHI::GetRHI()->CreateFence());
            s_frame_upload.fence->SetDebugName("Frame Upload Fence");
        }

        RHI::GPUBufferDesc vertex_buffer_desc = RHI::GPUBufferDesc::DefaultBuffer(0, RHI::GPUBufferFlag::Storage);
        vertex_buffer_desc.pool = s_memory_pools.geometry.get();
        s_vertex_pool.Initialize(VertexPoolCapacity, vertex_buffer_desc, "Vertex Pool");

        RHI::GPUBufferDesc index_buffer_desc = RHI::GPUBufferDesc::IndexBuffer(0);
        index_buffer_desc.pool = s_memory_pools.geometry.get();
        s_index_pool.Initialize(IndexPoolCapacity, index_buffer_desc, "Index Pool");

        RHI::GPUBufferDesc ring_buffer_desc = RHI::GPUBufferDesc::UploadBuffer(UploadRingCapacity);
        ring_buffer_desc.pool = s_memory_pools.upload.get();

        s_upload_queue.ring_buffer.reset(RHI::GetRHI()->CreateBuffer(ring_buffer_desc));
        s_upload_queue.ring_buffer->SetDebugName("Upload Ring");
        s_upload_queue.ring_data = static_cast<u8*>(s_upload_queue.ring_buffer->Lock());

        s_upload_queue.fence.reset(RHI::GetRHI()->CreateFence());
        s_upload_queue.fence->SetDebugName("Upload Fence");

        for (std::unique_ptr<RHI::GPUCommandList>& command_list : s_upload_queue.command_lists)
        {
            command_list.reset(RHI::GetRHI()->CreateCommandList({ RHI::GPUQueueFlag::Transfer }));
        }

        if (RHI::GetRHI()->GetAdapater().raytracing_support)
        {
            s_memory_pools.acceleration_structures.reset(RHI::GetRHI()->CreateMemoryPool(RHI::GPUMemoryPoolDesc::Blocks(RHI::GPUHeapType::Default)));

            RHI::GPUBufferDesc instance_buffer_desc = RHI::GPUBufferDesc::UploadBuffer(TopLevelInstanceSliceSize * RHI::CONCURRENT_FRAME_COUNT);
            instance_buffer_desc.pool = s_memory_pools.upload.get();

            s_acceleration_structures.instance_buffer.reset(RHI::GetRHI()->CreateBuffer(instance_buffer_desc));
            s_acceleration_structures.instance_buffer->SetDebugName("Top Level Instances");

            s_acceleration_structures.top_level_builder.reset(RHI::GetRHI()->CreateAccelerationStructureBuilder(RHI::GPUAccelerationStructureType::TopLevel));
            s_acceleration_structures.top_level_builder->SetInstances(s_acceleration_structures.instance_buffer.get(), 0, MaxTopLevelInstances);

            s_acceleration_structures.top_level = CreateStructureStorage(RHI::GPUAccelerationStructureType::TopLevel, s_acceleration_structures.top_level_builder->GetSizes(), "TLAS");

            s_acceleration_structures.top_level_index = GetDescriptorRegistry().acceleration_structures.Allocate();
            RHI::GetRHI()->SetAccelerationStructure(s_acceleration_structures.top_level_index, s_acceleration_structures.top_level.structure.get());
        }

        AssetManager& asset_manager = AssetManager::Get();
        asset_manager.RegisterAsset<Mesh>();
        asset_manager.RegisterAsset<Bitmap>();
        asset_manager.RegisterAsset<Font>();
        asset_manager.RegisterAsset<Shader>();

        Bitmap white;
        white.width = 1;
        white.height = 1;
        white.format = BitmapFormat::RGBA8;
        white.mip_count = 1;
        white.cpu_texels = { 255, 255, 255, 255 };

        RunBlocking(CreateTexture(DefaultTextureKey, std::move(white)), JobLane::Main);

        TickScheduler::Register(TickScheduler::Stage::Render, 0, "RenderFrame", TickRenderFrame);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("RenderFrame");
        ShutdownGraphics();
    }
};

DECLARE_MODULE(GraphicsModule);

// The Vertex the scripts' FFI declares, with the color as its packed u32.
static_assert(sizeof(Vertex) == 60 && sizeof(Color32) == 4);
static_assert(offsetof(Vertex, normal) == 12 && offsetof(Vertex, color) == 24 && offsetof(Vertex, uv0) == 28 && offsetof(Vertex, uv1) == 36 && offsetof(Vertex, tangent) == 44);

static uint64_t BuildMesh(Mesh mesh, const char* name)
{
    if (name == nullptr || mesh.vertices.empty() || mesh.faces.empty())
    {
        return 0;
    }

    const u64 key = HashName(name);
    Spawn(CreateMesh(key, std::move(mesh)), JobLane::Main);
    return key;
}

// The C bridge of the graphics module, declared in Graphics.h. Requests are taken at the
// end of the next frame.
extern "C"
{
GRAPHICS_API void Graphics_SetBackBufferExtent(uint32_t width, uint32_t height)
{
    SetBackBufferExtent(Vector2i(static_cast<i32>(width), static_cast<i32>(height)));
}

GRAPHICS_API void Graphics_RequestBackBufferReadback()
{
    s_readback.requested_texture.clear();
    s_readback.requested_back_buffer = true;
    s_readback.requested = true;
}

GRAPHICS_API void Graphics_RequestReadback(const char* texture_name)
{
    s_readback.requested_texture = texture_name;
    s_readback.requested_back_buffer = false;
    s_readback.requested = true;
}

GRAPHICS_API bool Graphics_GetLatestReadbackInfo(uint32_t* width, uint32_t* height, uint32_t* format, uint64_t* frame)
{
    TextureReadback readback;

    if (!GetLatestReadback(readback))
    {
        return false;
    }

    *width = readback.width;
    *height = readback.height;
    *format = static_cast<uint32_t>(readback.format);
    *frame = readback.frame;

    return true;
}

GRAPHICS_API bool Graphics_CopyLatestReadback(void* destination, uint64_t stride, uint64_t size)
{
    TextureReadback readback;

    if (!GetLatestReadback(readback) || readback.height == 0)
    {
        return false;
    }

    // The rows of the read-back are packed tightly.
    const u64 row_size = readback.pixels.size() / readback.height;

    if (stride < row_size || size < stride * (readback.height - 1) + row_size)
    {
        return false;
    }

    for (u32 row = 0; row < readback.height; ++row)
    {
        std::memcpy(
            static_cast<u8*>(destination) + row * stride,
            readback.pixels.data() + row * row_size,
            row_size);
    }

    return true;
}

GRAPHICS_API MeshBuilder* Graphics_CreateMeshBuilder()
{
    return new MeshBuilder();
}

GRAPHICS_API void Graphics_DestroyMeshBuilder(MeshBuilder* builder)
{
    delete builder;
}

GRAPHICS_API void Graphics_MeshBuilderAddTriangle(MeshBuilder* builder, const Vertex* a, const Vertex* b, const Vertex* c)
{
    builder->AddTriangle(*a, *b, *c);
}

GRAPHICS_API void Graphics_MeshBuilderAddQuad(MeshBuilder* builder, const Vertex* a, const Vertex* b, const Vertex* c, const Vertex* d)
{
    builder->AddQuad(*a, *b, *c, *d);
}

GRAPHICS_API void Graphics_MeshBuilderClear(MeshBuilder* builder)
{
    builder->Clear();
}

GRAPHICS_API uint64_t Graphics_MeshBuilderBuild(const MeshBuilder* builder, const char* name)
{
    return BuildMesh(builder->Build(), name);
}

GRAPHICS_API PrimitiveBuilder* Graphics_CreatePrimitiveBuilder()
{
    return new PrimitiveBuilder();
}

GRAPHICS_API void Graphics_DestroyPrimitiveBuilder(PrimitiveBuilder* builder)
{
    delete builder;
}

GRAPHICS_API void Graphics_PrimitiveBuilderSetColor(PrimitiveBuilder* builder, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    builder->SetColor(Color32(r, g, b, a));
}

GRAPHICS_API void Graphics_PrimitiveBuilderSetExtent(PrimitiveBuilder* builder, float x, float y, float z)
{
    builder->SetExtent(Vector3(x, y, z));
}

GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildTriangle(const PrimitiveBuilder* builder, const char* name)
{
    return BuildMesh(builder->BuildTriangle(), name);
}

GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildQuad(const PrimitiveBuilder* builder, const char* name)
{
    return BuildMesh(builder->BuildQuad(), name);
}

GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildBox(const PrimitiveBuilder* builder, const char* name)
{
    return BuildMesh(builder->BuildBox(), name);
}
}
