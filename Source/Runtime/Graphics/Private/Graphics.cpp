#include "Graphics.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Application.h>
#include <Asset.h>
#include <Assertion.h>
#include <Jobs/JobResume.h>
#include <Jobs/JobSystem.h>
#include <Log.h>
#include <Math/MathUtils.h>
#include <Module.h>
#include <TickScheduler.h>
#include <Window.h>

#include "GraphicsGlobals.h"
#include "GraphicsUtils.h"

// The Vertex the scripts' FFI declares, with the color as its packed u32.
static_assert(sizeof(Vertex) == 60 && sizeof(Color32) == 4);
static_assert(offsetof(Vertex, normal) == 12 && offsetof(Vertex, color) == 24 && offsetof(Vertex, uv0) == 28 && offsetof(Vertex, uv1) == 36 && offsetof(Vertex, tangent) == 44);

namespace
{
    // From when the module has started until it stops. Releases run at once while it is false.
    bool g_graphics_running = false;

    // The memory resources are created in, kept apart by what they are for.
    std::unique_ptr<RHI::GPUMemoryPool> g_graphics_render_graph_pool;
    std::unique_ptr<RHI::GPUMemoryPool> g_graphics_upload_pool;
    std::unique_ptr<RHI::GPUMemoryPool> g_graphics_geometry_pool;
    std::unique_ptr<RHI::GPUMemoryPool> g_graphics_texture_pool;
#if RK_HWRT
    std::unique_ptr<RHI::GPUMemoryPool> g_graphics_hwrt_pool;
#endif

    SlotAllocator g_graphics_texture_slots{ 0, GRAPHICS_TEXTURE_SLOT_COUNT, TextureSlotStride };
    SlotAllocator g_graphics_storage_texture_slots{ 0, GRAPHICS_STORAGE_TEXTURE_SLOT_COUNT };
    std::array<std::unique_ptr<RHI::GPUSampler>, static_cast<size_t>(SamplerType::Count)> g_graphics_samplers;

    DeferredReleaseQueue g_graphics_releases;

    // The main window, or null when the frames are drawn without one.
    OSWindow* g_graphics_window = nullptr;
    DelegateHandle g_graphics_resize_handle;
    DelegateHandle g_graphics_vsync_handle;

    std::unique_ptr<RHI::GPUSwapchain> g_graphics_swapchain;

    // The extent the back buffers are made at when the swapchain is next resized. A host without a
    // window sets it before the module starts.
    Vector2i g_graphics_target_extent;

    // The back buffers no longer match: a target extent was set, or the swapchain reported that it is
    // out of date.
    bool g_graphics_swapchain_stale = false;

    std::unique_ptr<RHI::GPUCommandList> g_graphics_command_list;
    RenderGraph g_graphics_render_graph;
    FrameAllocator g_graphics_frame_upload;
    bool g_graphics_frame_active = false;

    StreamingUploader g_graphics_uploader;
    BufferPool<Vertex> g_graphics_vertex_pool;
    BufferPool<u32> g_graphics_index_pool;
    std::unordered_map<u64, Texture2D> g_graphics_textures;
    std::unordered_map<u64, Mesh> g_graphics_meshes;

    PipelineCache g_graphics_pipelines;

    // A bit for each of Graphics' own shaders requested so far.
    u32 g_graphics_shaders_requested = 0;

#if RK_HWRT
    HWRTState g_graphics_hwrt;
#endif

    ReadbackRequest g_graphics_readback_request;

    // The size of each stat thumbnail texture, under its key.
    std::unordered_map<u64, std::pair<u32, u32>> g_graphics_thumbnail_sizes;

    // One list per frame in flight, as the timestamps of a frame are read when its slot comes round
    // again. The key owns the name the stat points at.
    std::array<std::vector<GPUTiming>, RHI::CONCURRENT_FRAME_COUNT> g_graphics_gpu_timings;
    std::unordered_map<std::string, std::unique_ptr<StatCycle>> g_graphics_gpu_stats;

    // When the last frame ended, and its smoothed duration, for the frame stats.
    u64 g_graphics_last_frame_end_ticks = 0;
    float g_graphics_smoothed_frame_ms = 0.0f;

    DECLARE_FLOAT_STAT(FrameTime, "Frame Time (ms)", GPU);
    DECLARE_FLOAT_STAT(FPS, "FPS", GPU);

    DECLARE_FLOAT_STAT(RenderGraphMemory, "VRAM Render Graph (MB)", GPU);
    DECLARE_FLOAT_STAT(UploadMemory, "VRAM Upload (MB)", GPU);
    DECLARE_FLOAT_STAT(GeometryMemory, "VRAM Geometry (MB)", GPU);
    DECLARE_FLOAT_STAT(TextureMemory, "VRAM Textures (MB)", GPU);
#if RK_HWRT
    DECLARE_FLOAT_STAT(HWRTMemory, "VRAM HWRT (MB)", GPU);
#endif

    // A call between two frames is counted with the next one, which is later than it has to be,
    // never earlier.
    void Retire(std::move_only_function<void()> release)
    {
        if (!g_graphics_running)
        {
            release();
            return;
        }

        g_graphics_releases.Add(RHI::GetFrameCounter(), std::move(release));
    }

    float GetPoolMegabytes(const RHI::GPUMemoryPool* pool)
    {
        return pool != nullptr ? static_cast<float>(RHI::GetRHI()->GetMemoryPoolUsage(pool) / (1024.0 * 1024.0)) : 0.0f;
    }

    void RequestGraphicsShaders()
    {
        AssetManager& assets = AssetManager::Get();

        for (u32 index = 0; index < std::size(GraphicsShaderKeys); ++index)
        {
            const u32 bit = 1u << index;

            if ((g_graphics_shaders_requested & bit) == 0 && assets.Exists(GraphicsShaderKeys[index]))
            {
                assets.Pin(GraphicsShaderKeys[index]);
                assets.LoadInBackground(GraphicsShaderKeys[index]);
                g_graphics_shaders_requested |= bit;
            }
        }
    }

    // The timestamps of the frame that last used this slot, which the GPU has finished.
    void ReadGPUTimings()
    {
        std::vector<GPUTiming>& timings = GetFrameGPUTimings();

        if (timings.empty())
        {
            return;
        }

        double timestamps[RHI::MAX_TIMESTAMP_COUNT];
        RHI::GetRHI()->GetTimestampResults(timestamps, RHI::MAX_TIMESTAMP_COUNT);

        for (const GPUTiming& timing : timings)
        {
            timing.stat->Add(Timespan(static_cast<u64>((timestamps[timing.end] - timestamps[timing.begin]) * TICK_MS)));
        }

        timings.clear();
    }

    // The frame time is the interval between the ends of two frames, which includes the wait for
    // vsync. FPS comes from the smoothed frame time, so a few short frames cannot inflate it.
    void UpdateFrameStats()
    {
        if (!StatGroup_GPU.IsEnabled())
        {
            g_graphics_last_frame_end_ticks = 0;
            g_graphics_smoothed_frame_ms = 0.0f;
            return;
        }

        const u64 end_ticks = Clock::GetTicks();

        if (g_graphics_last_frame_end_ticks != 0)
        {
            const float frame_ms = static_cast<float>(Clock::GetDelta(g_graphics_last_frame_end_ticks, end_ticks).ToMilliseconds());
            g_graphics_smoothed_frame_ms = g_graphics_smoothed_frame_ms == 0.0f ? frame_ms : g_graphics_smoothed_frame_ms + (frame_ms - g_graphics_smoothed_frame_ms) * 0.1f;

            SET_FLOAT_STAT(FrameTime, frame_ms);
            SET_FLOAT_STAT(FPS, 1000.0f / g_graphics_smoothed_frame_ms);
        }

        g_graphics_last_frame_end_ticks = end_ticks;

        SET_FLOAT_STAT(RenderGraphMemory, GetPoolMegabytes(g_graphics_render_graph_pool.get()));
        SET_FLOAT_STAT(UploadMemory, GetPoolMegabytes(g_graphics_upload_pool.get()));
        SET_FLOAT_STAT(GeometryMemory, GetPoolMegabytes(g_graphics_geometry_pool.get()));
        SET_FLOAT_STAT(TextureMemory, GetPoolMegabytes(g_graphics_texture_pool.get()));
#if RK_HWRT
        SET_FLOAT_STAT(HWRTMemory, GetPoolMegabytes(g_graphics_hwrt_pool.get()));
#endif
    }

    bool BeginFrame()
    {
        RequestGraphicsShaders();

        if (g_graphics_swapchain_stale)
        {
            // A minimized window has nothing to draw to, and the frame is skipped meanwhile.
            if (g_graphics_target_extent.x == 0 || g_graphics_target_extent.y == 0)
            {
                return false;
            }

            g_graphics_swapchain->ResizeBackBuffers(static_cast<u32>(g_graphics_target_extent.x), static_cast<u32>(g_graphics_target_extent.y));
            g_graphics_swapchain_stale = false;
        }

        if (!g_graphics_swapchain->AcquireNextBackBuffer())
        {
            g_graphics_swapchain_stale = true;
            return false;
        }

        // Acquiring waited for the frame that last used this slot, so its slice of the frame
        // upload, and what it and the frames before it read, are free.
        const u64 frame = RHI::GetFrameCounter();

        if (frame >= RHI::CONCURRENT_FRAME_COUNT)
        {
            g_graphics_releases.RunUntil(frame - RHI::CONCURRENT_FRAME_COUNT);
        }

        g_graphics_frame_upload.BeginFrame(RHI::GetCurrentFrame());

        ReadGPUTimings();

        g_graphics_command_list->Begin();
        g_graphics_command_list->BeginTimelineQuery();
        g_graphics_command_list->BeginPipelineQuery();

        ResetGraph(g_graphics_render_graph);
        g_graphics_frame_active = true;

        return true;
    }

    void EndFrame(const Frame& frame)
    {
        UpdateFrameStats();

        RHI::GPUCommandList& command_list = *g_graphics_command_list;
        g_graphics_uploader.Acquire(command_list);

        AddRequestedReadback(g_graphics_render_graph, frame.back_buffer);
        AddStatThumbnailPasses(g_graphics_render_graph, g_graphics_frame_upload);
        ExecuteGraph(g_graphics_render_graph, command_list);

        const u32 frame_end = command_list.EndTimelineQuery();

        if (StatGroup_GPU.IsEnabled())
        {
            GetFrameGPUTimings().push_back({ GetGPUStat("Frame"), 0, frame_end });
        }

        command_list.EndPipelineQuery();
        command_list.End();

        RHI::GetRHI()->Submit(&command_list, g_graphics_swapchain.get());
        g_graphics_frame_active = false;

        if (!g_graphics_swapchain->PresentBackBuffer())
        {
            g_graphics_swapchain_stale = true;
        }
    }

    RHI::GPUFormat GetBitmapGPUFormat(BitmapFormat format)
    {
        switch (format)
        {
            case BitmapFormat::RGBA8: return RHI::GPUFormat::RGBA8_UNORM;
            case BitmapFormat::BC5:   return RHI::GPUFormat::BC5_UNORM;
            case BitmapFormat::BC7:   return RHI::GPUFormat::BC7_UNORM;
        }

        return RHI::GPUFormat::Unknown;
    }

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

    // Keeps the aspect of the image.
    std::pair<u32, u32> GetThumbnailSize(u32 width, u32 height)
    {
        const u32 longest = Math::Max(width, height);

        if (longest <= GRAPHICS_STAT_THUMBNAIL_SIZE)
        {
            return { width, height };
        }

        return {
            Math::Max(1u, static_cast<u32>(static_cast<u64>(width) * GRAPHICS_STAT_THUMBNAIL_SIZE / longest)),
            Math::Max(1u, static_cast<u32>(static_cast<u64>(height) * GRAPHICS_STAT_THUMBNAIL_SIZE / longest))
        };
    }

    // Replaces the thumbnail under the key. It is UNORM and the UI reads it through its sRGB
    // view, so the pass writes it encoded.
    Texture2D* CreateThumbnailTexture(u64 key, u32 width, u32 height)
    {
        Graphics::DestroyTexture(key);

        RHI::GPUTextureDesc desc = RHI::GPUTextureDesc::Texture2D(RHI::GPUFormat::RGBA8_UNORM, width, height, RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::UAV | RHI::GPUTextureFlag::SRGBView);
        desc.pool = g_graphics_texture_pool.get();

        Texture2D texture;
        texture.image.reset(RHI::GetRHI()->CreateTexture(desc));
        texture.image->SetDebugName("Thumbnail");

        if (!RegisterTexture(texture, SamplerType::LinearClamp, true))
        {
            return nullptr;
        }

        return &g_graphics_textures.emplace(key, std::move(texture)).first->second;
    }

#if RK_HWRT
    HWRTStorage CreateHWRTStorage(RHI::GPUMemoryPool* pool, RHI::GPUAccelerationStructureType type, const RHI::GPUAccelerationStructureSizes& sizes, const char* debug_name)
    {
        RHI::GPUBufferDesc desc = RHI::GPUBufferDesc::DefaultBuffer(sizes.structure_size, RHI::GPUBufferFlag::AccelerationStructure);
        desc.pool = pool;

        HWRTStorage storage;
        storage.buffer.reset(RHI::GetRHI()->CreateBuffer(desc));
        storage.buffer->SetDebugName(debug_name);
        storage.structure.reset(RHI::GetRHI()->CreateAccelerationStructure(type, storage.buffer.get()));
        storage.structure->SetDebugName(debug_name);
        storage.scratch_size = sizes.scratch_size;

        return storage;
    }

    // One geometry for each submesh. It holds the addresses of the pools, which move as they
    // grow, so it is made when it is used.
    std::unique_ptr<RHI::GPUAccelerationStructureBuilder> CreateHWRTBottomLevelBuilder(const Mesh& mesh)
    {
        std::unique_ptr<RHI::GPUAccelerationStructureBuilder> builder(RHI::GetRHI()->CreateAccelerationStructureBuilder(RHI::GPUAccelerationStructureType::BottomLevel));

        for (const Submesh& submesh : mesh.submeshes)
        {
            RHI::GPUAccelerationStructureTriangles triangles;
            triangles.vertex_buffer = g_graphics_vertex_pool.GetBuffer();
            triangles.vertex_offset = mesh.allocation.vertices.offset * sizeof(Vertex);
            triangles.vertex_format = RHI::GPUFormat::RGB32_FLOAT;
            triangles.vertex_stride = sizeof(Vertex);
            triangles.vertex_count = static_cast<u32>(mesh.allocation.vertices.size);
            triangles.index_buffer = g_graphics_index_pool.GetBuffer();
            triangles.index_offset = (mesh.allocation.indices.offset + submesh.first_index) * sizeof(u32);
            triangles.index_count = submesh.index_count;

            builder->AddTriangles(triangles);
        }

        return builder;
    }
#endif

    void TickRenderFrame(float)
    {
        RenderGraphicsFrame();
    }

    uint64_t BuildMesh(Mesh mesh, const char* name)
    {
        if (name == nullptr || mesh.vertices.empty() || mesh.faces.empty())
        {
            return 0;
        }

        const u64 key = HashName(name);
        Spawn(Graphics::CreateMesh(key, std::move(mesh)), JobLane::Main);
        return key;
    }
}

Vector2i Graphics::GetBackBufferExtent()
{
    return g_graphics_running ? g_graphics_swapchain->GetBackBufferSize() : g_graphics_target_extent;
}

void Graphics::SetBackBufferExtent(Vector2i extent)
{
    g_graphics_target_extent = extent;
    g_graphics_swapchain_stale = true;
}

GraphicsPipelineHandle Graphics::GetGraphicsPipeline(const GraphicsPipelineKey& key)
{
    return g_graphics_pipelines.GetGraphics(key);
}

ComputePipelineHandle Graphics::GetComputePipeline(u64 compute_shader)
{
    return g_graphics_pipelines.GetCompute(compute_shader);
}

Task<bool> Graphics::CreateTexture(u64 key, Bitmap bitmap)
{
    bitmap.texels.size = bitmap.cpu_texels.size();

    TextureUpload texture_upload = co_await BeginTextureUpload(bitmap);
    std::memcpy(texture_upload.texels, bitmap.cpu_texels.data(), bitmap.cpu_texels.size());

    co_return co_await EndTextureUpload(key, bitmap, std::move(texture_upload));
}

void Graphics::DestroyTexture(u64 key)
{
    const auto existing = g_graphics_textures.find(key);

    if (existing == g_graphics_textures.end())
    {
        return;
    }

    // A texture unloaded before a frame acquired it is never acquired.
    g_graphics_uploader.ForgetAcquires(existing->second.image.get());
    g_graphics_thumbnail_sizes.erase(key);
    g_graphics_textures.erase(existing);
}

const Texture2D* Graphics::FindTexture(u64 key)
{
    const auto existing = g_graphics_textures.find(key);

    return existing != g_graphics_textures.end() ? &existing->second : nullptr;
}

Task<bool> Graphics::CreateMesh(u64 key, Mesh mesh)
{
    if (mesh.vertices.empty() || mesh.faces.empty())
    {
        co_return false;
    }

    Mesh resident = AllocateMesh(mesh, static_cast<u32>(mesh.vertices.size()), static_cast<u32>(mesh.faces.size() * 3));

    const u64 vertex_size = static_cast<u64>(resident.vertex_count) * sizeof(Vertex);
    const u64 index_size = static_cast<u64>(resident.index_count) * sizeof(u32);

    StreamingUploader& uploader = g_graphics_uploader;
    StreamingUploader::Upload* upload = co_await uploader.Allocate(vertex_size + index_size);
    std::memcpy(uploader.GetData(*upload), mesh.vertices.data(), vertex_size);
    std::memcpy(uploader.GetData(*upload) + vertex_size, mesh.faces.data(), index_size);

    co_await UploadMesh(key, std::move(resident), upload);

    co_return true;
}

void Graphics::DestroyMesh(u64 key)
{
    const auto existing = g_graphics_meshes.find(key);

    if (existing == g_graphics_meshes.end())
    {
        return;
    }

#if RK_HWRT
    DestroyHWRTBottomLevel(key);
#endif

    g_graphics_vertex_pool.Free(existing->second.allocation.vertices);
    g_graphics_index_pool.Free(existing->second.allocation.indices);
    g_graphics_meshes.erase(existing);
}

const Mesh* Graphics::FindMesh(u64 key)
{
    const auto existing = g_graphics_meshes.find(key);

    return existing != g_graphics_meshes.end() ? &existing->second : nullptr;
}

#if RK_HWRT
HWRTScene Graphics::BuildHWRTScene(RenderGraph& graph, std::span<const HWRTInstance> instances)
{
    ensure(RHI::GetRHI()->GetAdapter().raytracing_support && instances.size() <= GRAPHICS_HWRT_MAX_INSTANCES);

    HWRTState& hwrt = g_graphics_hwrt;

    if (!hwrt.pending.empty())
    {
        AddHWRTBottomLevelPass(graph);
    }

    const u64 instance_offset = static_cast<u64>(RHI::GetCurrentFrame()) * HWRTInstanceSliceSize;
    u8* destination = static_cast<u8*>(hwrt.instance_buffer->Lock()) + instance_offset;

    for (const HWRTInstance& instance : instances)
    {
        RHI::GPUAccelerationStructureInstance native;
        native.custom_index = instance.custom_index;
        native.blas = hwrt.bottom_levels.at(instance.mesh).structure.get();

        // The matrix has its translation in the last row, and the native one in the last column.
        std::memcpy(native.transform, instance.transform.Transpose().Data, sizeof(native.transform));

        RHI::GetRHI()->WriteAccelerationStructureInstance(destination, native);
        destination += RHI::ACCELERATION_STRUCTURE_INSTANCE_SIZE;
    }

    hwrt.instance_buffer->Unlock();

    const BufferHandle top_level = graph.ImportBuffer("HWRTTopLevel", *hwrt.top_level.buffer, RHI::GPUAccessType::AccelerationStructureRead, RHI::GPUAccessType::AccelerationStructureRead);
    const BufferHandle scratch = graph.CreateBuffer("HWRTTopLevelScratch", RHI::GPUBufferDesc::DefaultBuffer(hwrt.top_level.scratch_size, RHI::GPUBufferFlag::Storage));

    const BufferUse uses[] =
    {
        { top_level, RHI::GPUAccessType::AccelerationStructureBuild, ResourceUsage::Write },
        { scratch, RHI::GPUAccessType::AccelerationStructureBuild, ResourceUsage::Write }
    };

    graph.AddComputePass({ { "HWRTTopLevel" }, {}, uses }, [&graph, scratch, instance_offset, count = static_cast<u32>(instances.size())](PassContext& context)
    {
        HWRTState& state = g_graphics_hwrt;
        state.top_level_builder->SetInstances(state.instance_buffer.get(), instance_offset, count);

        GetPassCommandList(context).BuildAccelerationStructure(state.top_level_builder.get(), state.top_level.structure.get(), graph.GetState().buffers[scratch.index].buffer);
    });

    return { top_level, hwrt.top_level_index };
}
#endif

extern "C"
{
GRAPHICS_API void Graphics_SetBackBufferExtent(uint32_t width, uint32_t height)
{
    Graphics::SetBackBufferExtent(Vector2i(static_cast<i32>(width), static_cast<i32>(height)));
}

GRAPHICS_API void Graphics_RequestBackBufferReadback()
{
    g_graphics_readback_request.texture.clear();
    g_graphics_readback_request.back_buffer = true;
    g_graphics_readback_request.requested = true;
}

GRAPHICS_API void Graphics_RequestReadback(const char* texture_name)
{
    g_graphics_readback_request.texture = texture_name;
    g_graphics_readback_request.back_buffer = false;
    g_graphics_readback_request.requested = true;
}

GRAPHICS_API bool Graphics_GetLatestReadbackInfo(uint32_t* width, uint32_t* height, uint32_t* format, uint64_t* frame)
{
    TextureReadbackImage readback;

    if (!g_graphics_readback_request.readback.GetLatest(readback))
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
    TextureReadbackImage readback;

    if (!g_graphics_readback_request.readback.GetLatest(readback) || readback.height == 0)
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

void RetireGPUObject(void* object, void (*destroy)(void*))
{
    Retire([object, destroy]
    {
        destroy(object);
    });
}

void InitializeGraphics()
{
    RHI::IRHI& rhi = *RHI::GetRHI();

    g_graphics_render_graph_pool.reset(rhi.CreateMemoryPool(RHI::GPUMemoryPoolDesc::Blocks(RHI::GPUHeapType::Default)));
    g_graphics_upload_pool.reset(rhi.CreateMemoryPool(RHI::GPUMemoryPoolDesc::Dedicated(RHI::GPUHeapType::Upload)));
    g_graphics_geometry_pool.reset(rhi.CreateMemoryPool(RHI::GPUMemoryPoolDesc::Dedicated(RHI::GPUHeapType::Default)));
    g_graphics_texture_pool.reset(rhi.CreateMemoryPool(RHI::GPUMemoryPoolDesc::Blocks(RHI::GPUHeapType::Default)));

    g_graphics_texture_slots = SlotAllocator(0, GRAPHICS_TEXTURE_SLOT_COUNT, TextureSlotStride);
    g_graphics_storage_texture_slots = SlotAllocator(0, GRAPHICS_STORAGE_TEXTURE_SLOT_COUNT);
    CreateSamplers();

    g_graphics_frame_upload.Initialize(GRAPHICS_FRAME_UPLOAD_CAPACITY, g_graphics_upload_pool.get());
    g_graphics_render_graph.Initialize(g_graphics_render_graph_pool.get(), g_graphics_frame_upload, g_graphics_pipelines);
    g_graphics_uploader.Initialize(g_graphics_upload_pool.get());

    RHI::GPUBufferDesc vertex_desc = RHI::GPUBufferDesc::DefaultBuffer(0, RHI::GPUBufferFlag::Storage);
    vertex_desc.pool = g_graphics_geometry_pool.get();
    g_graphics_vertex_pool.Initialize(GRAPHICS_VERTEX_POOL_CAPACITY, vertex_desc, "VertexPool");

    RHI::GPUBufferDesc index_desc = RHI::GPUBufferDesc::IndexBuffer(0);
    index_desc.pool = g_graphics_geometry_pool.get();
    g_graphics_index_pool.Initialize(GRAPHICS_INDEX_POOL_CAPACITY, index_desc, "IndexPool");

#if RK_HWRT
    InitializeHWRT();
#endif

    // The main window sets the extent of the back buffers as it is resized. Without one, the host
    // sets it, and reads the frames back.
    RHI::GPUSwapchainDesc swapchain_desc;
    swapchain_desc.backbuffer_count = RHI::CONCURRENT_FRAME_COUNT;
    swapchain_desc.backbuffer_format = BackBufferFormat;

    g_graphics_window = Application::Get().GetMainWindow();

    if (g_graphics_window != nullptr)
    {
        // The window reports its size in screen coordinates, and the back buffers are the size
        // of its framebuffer.
        g_graphics_target_extent = g_graphics_window->GetFramebufferSize();

        g_graphics_resize_handle = g_graphics_window->on_window_resize_multicast.Add([](Vector2i)
        {
            g_graphics_target_extent = g_graphics_window->GetFramebufferSize();
            g_graphics_swapchain_stale = true;
        });

        g_graphics_vsync_handle = g_graphics_window->on_vsync_changed_multicast.Add([](EVSyncMode mode)
        {
            g_graphics_swapchain->SetPresentMode(GetPresentMode(mode));
            g_graphics_swapchain_stale = true;
        });

        swapchain_desc.present_mode = GetPresentMode(g_graphics_window->GetVSyncMode());
        swapchain_desc.window_platform.hwnd = static_cast<HWND>(g_graphics_window->GetNativeWindowHandle());
    }

    ensure(g_graphics_target_extent.x > 0 && g_graphics_target_extent.y > 0, "Without a window, SetBackBufferExtent gives the extent before the graphics module starts");

    swapchain_desc.backbuffer_width = static_cast<u32>(g_graphics_target_extent.x);
    swapchain_desc.backbuffer_height = static_cast<u32>(g_graphics_target_extent.y);

    g_graphics_swapchain.reset(rhi.CreateSwapchain(swapchain_desc));
    g_graphics_command_list.reset(rhi.CreateCommandList({ RHI::GPUQueueFlag::Graphics }));
    g_graphics_swapchain_stale = false;

    g_graphics_running = true;
}

// Leaves every global as it was before InitializeGraphics, as nothing GPU-side may outlive the RHI.
void ShutdownGraphics()
{
    RHI::GetRHI()->WaitIdle();

    if (g_graphics_window != nullptr)
    {
        g_graphics_window->on_window_resize_multicast.Remove(g_graphics_resize_handle);
        g_graphics_window->on_vsync_changed_multicast.Remove(g_graphics_vsync_handle);
        g_graphics_window = nullptr;
    }

    g_graphics_readback_request.readback.Reset();
    DestroyGraphResources(g_graphics_render_graph);

    // Nothing reads anything any more, so the releases run at once from here on.
    g_graphics_releases.RunAll();
    g_graphics_running = false;

    g_graphics_uploader.Shutdown();

    // The stats leave the registry here, while it is still alive.
    g_graphics_gpu_timings = {};
    g_graphics_gpu_stats.clear();

    g_graphics_thumbnail_sizes.clear();
    g_graphics_readback_request.texture.clear();
    g_graphics_readback_request.back_buffer = false;
    g_graphics_readback_request.requested = false;

#if RK_HWRT
    ShutdownHWRT();
#endif

    g_graphics_pipelines.Clear();
    g_graphics_meshes.clear();
    g_graphics_textures.clear();
    g_graphics_index_pool.Reset();
    g_graphics_vertex_pool.Reset();
    g_graphics_frame_upload.Reset();
    g_graphics_command_list.reset();
    g_graphics_swapchain.reset();
    g_graphics_samplers = {};

#if RK_HWRT
    g_graphics_hwrt_pool.reset();
#endif
    g_graphics_texture_pool.reset();
    g_graphics_geometry_pool.reset();
    g_graphics_upload_pool.reset();
    g_graphics_render_graph_pool.reset();

    g_graphics_swapchain_stale = false;
    g_graphics_frame_active = false;
    g_graphics_shaders_requested = 0;
    g_graphics_last_frame_end_ticks = 0;
    g_graphics_smoothed_frame_ms = 0.0f;
}

void RenderGraphicsFrame()
{
    if (!BeginFrame())
    {
        return;
    }

    // The pools are written by the transfer queue, which the frame waits for, so they are General
    // between frames.
    Frame frame{ g_graphics_render_graph, g_graphics_frame_upload, RHI::GetFrameCounter(), g_graphics_swapchain->GetBackBufferSize() };
    frame.back_buffer = g_graphics_render_graph.ImportTexture("BackBuffer", *g_graphics_swapchain->GetBackBufferTexture(), RHI::GPUTextureLayout::Undefined, RHI::GPUTextureLayout::Present);
    frame.vertex_pool = g_graphics_render_graph.ImportBuffer("VertexPool", g_graphics_vertex_pool, RHI::GPUAccessType::General, RHI::GPUAccessType::General);
    frame.index_pool = g_graphics_render_graph.ImportBuffer("IndexPool", g_graphics_index_pool, RHI::GPUAccessType::General, RHI::GPUAccessType::General);

    OnRecordFrame.Broadcast(frame);
    EndFrame(frame);
}

bool Texture2D::IsValid() const
{
    return image != nullptr && texture_index != InvalidResourceIndex;
}

Texture2D::~Texture2D()
{
    RetireSlots();
}

Texture2D::Texture2D(Texture2D&& other) noexcept
    : image(std::move(other.image))
    , texture_index(std::exchange(other.texture_index, InvalidResourceIndex))
    , sampler_index(std::exchange(other.sampler_index, InvalidResourceIndex))
    , storage_index(std::exchange(other.storage_index, InvalidResourceIndex))
{
}

Texture2D& Texture2D::operator=(Texture2D&& other) noexcept
{
    if (this != &other)
    {
        RetireSlots();

        image = std::move(other.image);
        texture_index = std::exchange(other.texture_index, InvalidResourceIndex);
        sampler_index = std::exchange(other.sampler_index, InvalidResourceIndex);
        storage_index = std::exchange(other.storage_index, InvalidResourceIndex);
    }

    return *this;
}

// Retired before the image the slots point at.
void Texture2D::RetireSlots()
{
    if (texture_index != InvalidResourceIndex || storage_index != InvalidResourceIndex)
    {
        Retire([texture = texture_index, storage = storage_index]
        {
            if (!g_graphics_running)
            {
                return;
            }

            if (texture != InvalidResourceIndex)
            {
                g_graphics_texture_slots.Release(texture);
            }

            if (storage != InvalidResourceIndex)
            {
                g_graphics_storage_texture_slots.Release(storage);
            }
        });
    }

    texture_index = InvalidResourceIndex;
    sampler_index = InvalidResourceIndex;
    storage_index = InvalidResourceIndex;
}

void StreamingUploader::Initialize(RHI::GPUMemoryPool* pool)
{
    RHI::GPUBufferDesc desc = RHI::GPUBufferDesc::UploadBuffer(GRAPHICS_UPLOAD_RING_CAPACITY);
    desc.pool = pool;

    ring.reset(RHI::GetRHI()->CreateBuffer(desc));
    ring->SetDebugName("Upload Ring");
    ring_data = static_cast<u8*>(ring->Lock());

    fence.reset(RHI::GetRHI()->CreateFence());
    fence->SetDebugName("Upload Fence");

    for (std::unique_ptr<RHI::GPUCommandList>& command_list : command_lists)
    {
        command_list.reset(RHI::GetRHI()->CreateCommandList({ RHI::GPUQueueFlag::Transfer }));
    }
}

void StreamingUploader::Shutdown()
{
    if (ring_data != nullptr)
    {
        ring->Unlock();
    }

    ring.reset();
    ring_data = nullptr;
    command_lists = {};
    fence.reset();
    uploads.clear();
    recorders.clear();
    waiters.clear();
    acquires.clear();
}

// Gives back the blocks of the uploads the GPU has finished, in the order they were taken.
void StreamingUploader::Retire()
{
    const u64 completed = fence->GetCompletedValue();

    while (!uploads.empty() && uploads.front().value != 0 && uploads.front().value <= completed)
    {
        tail = uploads.front().end;
        uploads.pop_front();
    }
}

// A job of the main lane, so it runs in the frame's pump and in whatever waits on the main thread.
void StreamingUploader::Poll(void*)
{
    if (!g_graphics_running)
    {
        return;
    }

    StreamingUploader& uploader = g_graphics_uploader;
    JobSystem& jobs = JobSystem::Get();
    const u64 completed = uploader.fence->GetCompletedValue();

    std::erase_if(uploader.waiters, [&](const Waiter& waiter)
    {
        if (waiter.value > completed)
        {
            return false;
        }

        jobs.Schedule(MakeResumeJob(waiter.coroutine), JobLane::Main);
        return true;
    });

    uploader.polling = !uploader.waiters.empty();

    if (uploader.polling)
    {
        jobs.Schedule(Job{ Poll, nullptr }, JobLane::Main);
    }
}

void StreamingUploader::WaitAwaiter::await_suspend(std::coroutine_handle<> coroutine) const
{
    StreamingUploader& uploader = g_graphics_uploader;
    uploader.waiters.push_back({ value, coroutine });

    if (!uploader.polling)
    {
        uploader.polling = true;
        JobSystem::Get().Schedule(Job{ Poll, nullptr }, JobLane::Main);
    }
}

void StreamingUploader::WaitAwaiter::await_resume() const
{
    g_graphics_uploader.Retire();
}

// While the uploads in flight hold the space, it waits for the newest of them, so the ring frees
// up as the GPU finishes instead of the main thread waiting on it.
Task<StreamingUploader::Upload*> StreamingUploader::Allocate(u64 size)
{

    ensure(size <= GRAPHICS_UPLOAD_RING_CAPACITY);

    while (true)
    {
        u64 start = (head + GRAPHICS_UPLOAD_ALIGNMENT - 1) & ~(GRAPHICS_UPLOAD_ALIGNMENT - 1);

        // A block never wraps around the end of the ring.
        if (start % GRAPHICS_UPLOAD_RING_CAPACITY + size > GRAPHICS_UPLOAD_RING_CAPACITY)
        {
            start += GRAPHICS_UPLOAD_RING_CAPACITY - start % GRAPHICS_UPLOAD_RING_CAPACITY;
        }

        if (start + size - tail <= GRAPHICS_UPLOAD_RING_CAPACITY)
        {
            head = start + size;

            Upload& upload = uploads.emplace_back();
            upload.offset = start % GRAPHICS_UPLOAD_RING_CAPACITY;
            upload.end = head;

            co_return &upload;
        }

        co_await WaitAwaiter{ last_value };
    }
}

// Runs in the next pump of the main thread, so the uploads that reach it before then share the
// command list.
Task<void> StreamingUploader::Flush()
{

    const u64 value = last_value + 1;

    // The list was last submitted by the batch GRAPHICS_UPLOAD_COMMAND_LIST_COUNT values before.
    if (value > GRAPHICS_UPLOAD_COMMAND_LIST_COUNT && fence->GetCompletedValue() < value - GRAPHICS_UPLOAD_COMMAND_LIST_COUNT)
    {
        co_await WaitAwaiter{ value - GRAPHICS_UPLOAD_COMMAND_LIST_COUNT };
    }

    // Taken before any resumes, so the next upload to reach the main thread posts the next flush.
    const std::vector<std::coroutine_handle<>> batch = std::exchange(recorders, {});
    RHI::GPUCommandList* command_list = command_lists[value % GRAPHICS_UPLOAD_COMMAND_LIST_COUNT].get();

    last_value = value;
    command_list->Begin();

    for (std::coroutine_handle<> recorder : batch)
    {
        recorder.resume();
    }

    command_list->End();

    RHI::GetRHI()->Submit(command_list, fence.get(), value);
}

void StreamingUploader::RecordAwaiter::await_suspend(std::coroutine_handle<> coroutine) const
{
    StreamingUploader& uploader = g_graphics_uploader;

    if (uploader.recorders.empty())
    {
        Spawn(uploader.Flush(), JobLane::Main);
    }

    uploader.recorders.push_back(coroutine);
}

RHI::GPUCommandList* StreamingUploader::RecordAwaiter::await_resume() const
{
    StreamingUploader& uploader = g_graphics_uploader;
    upload.value = uploader.last_value;

    return uploader.command_lists[upload.value % GRAPHICS_UPLOAD_COMMAND_LIST_COUNT].get();
}

void StreamingUploader::AddAcquire(const RHI::GPUTextureBarrier& acquire)
{
    acquires.push_back(acquire);
    MarkUploaded();
}

void StreamingUploader::MarkUploaded()
{
    // The next frame waits for all the GPU has uploaded so far.
    acquire_value = fence->GetCompletedValue();
}

void StreamingUploader::ForgetAcquires(const RHI::GPUTexture* image)
{
    std::erase_if(acquires, [image](const RHI::GPUTextureBarrier& acquire)
    {
        return acquire.texture == image;
    });
}

void StreamingUploader::Acquire(RHI::GPUCommandList& command_list)
{
    if (acquire_value == 0)
    {
        return;
    }

    if (!acquires.empty())
    {
        command_list.Barrier(nullptr, 0, acquires.data(), static_cast<u32>(acquires.size()));
    }

    RHI::GetRHI()->Wait(RHI::GPUQueueFlag::Graphics, fence.get(), acquire_value);

    acquires.clear();
    acquire_value = 0;
}

// The counter moves on when a frame presents, and a frame waits for the one
// CONCURRENT_FRAME_COUNT before it when it acquires its back buffer, so between frames the
// counter is one ahead of that.
bool IsFrameFinished(u64 frame)
{
    if (!g_graphics_running)
    {
        return true;
    }

    const bool active = g_graphics_frame_active;

    return frame + RHI::CONCURRENT_FRAME_COUNT + (active ? 0 : 1) <= RHI::GetFrameCounter();
}

std::vector<GPUTiming>& GetFrameGPUTimings()
{
    return g_graphics_gpu_timings[RHI::GetCurrentFrame()];
}

StatCycle* GetGPUStat(const std::string& name)
{
    const auto [entry, inserted] = g_graphics_gpu_stats.try_emplace(name);

    if (inserted)
    {
        entry->second = std::make_unique<StatCycle>(entry->first.c_str(), StatGroup_GPU);
    }

    return entry->second.get();
}

void CreateSamplers()
{
    const auto make = [](RHI::GPUSamplerDesc desc)
    {
        desc.maxLod = 1000.0f;
        return desc;
    };

    RHI::GPUSamplerDesc point_repeat = RHI::GPUSamplerDesc::PointClamp();
    point_repeat.addressU = point_repeat.addressV = point_repeat.addressW = RHI::GPUSamplerAddressMode::Repeat;

    RHI::GPUSamplerDesc anisotropic = RHI::GPUSamplerDesc::LinearRepeat();
    anisotropic.maxAnisotropy = GRAPHICS_MAX_ANISOTROPY;
    anisotropic.anisotropyEnable = true;

    const RHI::GPUSamplerDesc descs[] =
    {
        make(RHI::GPUSamplerDesc::LinearClamp()),
        make(RHI::GPUSamplerDesc::LinearRepeat()),
        make(RHI::GPUSamplerDesc::PointClamp()),
        make(point_repeat),
        make(anisotropic)
    };

    static_assert(std::size(descs) == static_cast<size_t>(SamplerType::Count));

    for (u32 index = 0; index < std::size(descs); ++index)
    {
        g_graphics_samplers[index].reset(RHI::GetRHI()->CreateSampler(descs[index]));
        RHI::GetRHI()->SetSampler(index, g_graphics_samplers[index].get());
    }
}

bool RegisterTexture(Texture2D& texture, SamplerType sampler, bool storage)
{

    const u32 texture_index = g_graphics_texture_slots.Allocate();

    if (texture_index == InvalidResourceIndex)
    {
        Log::Error("[Graphics] Every bindless texture slot is taken\n");
        return false;
    }

    u32 storage_index = InvalidResourceIndex;

    if (storage)
    {
        storage_index = g_graphics_storage_texture_slots.Allocate();

        if (storage_index == InvalidResourceIndex)
        {
            Log::Error("[Graphics] Every bindless storage texture slot is taken\n");
            g_graphics_texture_slots.Release(texture_index);
            return false;
        }

        RHI::GetRHI()->SetRWTexture(storage_index, texture.image.get(), 0);
    }

    RHI::GetRHI()->SetTexture(texture_index, texture.image.get());

    texture.texture_index = texture_index;
    texture.sampler_index = static_cast<u32>(sampler);
    texture.storage_index = storage_index;

    return true;
}

Task<TextureUpload> BeginTextureUpload(const Bitmap& bitmap)
{

    RHI::GPUTextureDesc desc = RHI::GPUTextureDesc::Texture2D(
        GetBitmapGPUFormat(bitmap.format),
        bitmap.width,
        bitmap.height,
        RHI::GPUTextureFlag::TransferDst | RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::SRGBView,
        bitmap.mip_count);
    desc.pool = g_graphics_texture_pool.get();

    TextureUpload texture_upload;
    texture_upload.texture.image.reset(RHI::GetRHI()->CreateTexture(desc));
    texture_upload.texture.image->SetDebugName("Texture2D");
    texture_upload.upload = co_await g_graphics_uploader.Allocate(bitmap.texels.size);
    texture_upload.texels = g_graphics_uploader.GetData(*texture_upload.upload);

    co_return std::move(texture_upload);
}

Task<bool> EndTextureUpload(u64 key, const Bitmap& bitmap, TextureUpload texture_upload)
{
    StreamingUploader& uploader = g_graphics_uploader;
    RHI::GPUTexture* image = texture_upload.texture.image.get();
    StreamingUploader::Upload& upload = *texture_upload.upload;

    RHI::GPUCommandList* command_list = co_await StreamingUploader::RecordAwaiter{ upload };
    command_list->Barrier(RHI::GPUTextureBarrier{ image, RHI::GPUTextureLayout::Undefined, RHI::GPUTextureLayout::TransferDst });

    for (u32 mip = 0; mip < bitmap.mip_count; ++mip)
    {
        const u32 width = Math::Max(bitmap.width >> mip, 1u);
        const u32 height = Math::Max(bitmap.height >> mip, 1u);

        command_list->CopyBufferToTexture(uploader.GetRing(), upload.offset + GetBitmapMipOffset(bitmap, mip), image, width, height, mip, 0);
    }

    // The transfer queue releases the texture, and the next frame acquires it with the same
    // barrier.
    const RHI::GPUTextureBarrier handover{ image, RHI::GPUTextureLayout::TransferDst, RHI::GPUTextureLayout::ShaderReadOnly, RHI::GPUQueueFlag::Transfer, RHI::GPUQueueFlag::Graphics };
    command_list->Barrier(handover);

    co_await StreamingUploader::WaitAwaiter{ upload.value };

    if (!g_graphics_running)
    {
        co_return false;
    }

    g_graphics_uploader.AddAcquire(handover);
    Graphics::DestroyTexture(key);

    if (!RegisterTexture(texture_upload.texture, SamplerType::AnisotropicRepeat, false))
    {
        co_return false;
    }

    g_graphics_textures.emplace(key, std::move(texture_upload.texture));
    co_return true;
}

Mesh AllocateMesh(const Mesh& mesh, u32 vertex_count, u32 index_count)
{

    Mesh resident;
    resident.submeshes = mesh.submeshes;
    resident.material_slots = mesh.material_slots;
    resident.aabb = mesh.aabb;
    resident.vertex_count = vertex_count;
    resident.index_count = index_count;
    resident.allocation.vertices = g_graphics_vertex_pool.Allocate(vertex_count);
    resident.allocation.indices = g_graphics_index_pool.Allocate(index_count);

    return resident;
}

Task<void> UploadMesh(u64 key, Mesh mesh, StreamingUploader::Upload* upload)
{
    const u64 vertex_size = static_cast<u64>(mesh.vertex_count) * sizeof(Vertex);
    const u64 index_size = static_cast<u64>(mesh.index_count) * sizeof(u32);

    RHI::GPUCommandList* command_list = co_await StreamingUploader::RecordAwaiter{ *upload };
    command_list->CopyBufferToBuffer(g_graphics_uploader.GetRing(), g_graphics_vertex_pool.GetBuffer(), vertex_size, upload->offset, mesh.allocation.vertices.offset * sizeof(Vertex));
    command_list->CopyBufferToBuffer(g_graphics_uploader.GetRing(), g_graphics_index_pool.GetBuffer(), index_size, upload->offset + vertex_size, mesh.allocation.indices.offset * sizeof(u32));

    co_await StreamingUploader::WaitAwaiter{ upload->value };

    if (!g_graphics_running)
    {
        co_return;
    }

    g_graphics_uploader.MarkUploaded();
    Graphics::DestroyMesh(key);
    g_graphics_meshes.emplace(key, std::move(mesh));

#if RK_HWRT
    if (RHI::GetRHI()->GetAdapter().raytracing_support)
    {
        CreateHWRTBottomLevel(key);
    }
#endif
}

// Each image array stat shown gets a compute pass after every other, so an overlay shows the
// thumbnails from the next frame on.
void AddStatThumbnailPasses(RenderGraph& graph, FrameAllocator& upload)
{

    for (StatBase* stat : Stats::GetStats())
    {
        if (stat->GetType() != StatType::ImageArray || !stat->GetGroup().IsEnabled())
        {
            continue;
        }

        if (!g_graphics_pipelines.HasShader(StatThumbnailShaderKey))
        {
            return;
        }

        const ComputePipelineHandle pipeline = Graphics::GetComputePipeline(StatThumbnailShaderKey);
        StatImageArray& images = static_cast<StatImageArray&>(*stat);

        for (u32 index = 0; index < images.GetImages().size(); ++index)
        {
            const StatImage& image = images.GetImages()[index];
            const TextureNode* source = FindGraphTexture(graph, image.texture);
            const TextureNode* mask = image.mask != nullptr ? FindGraphTexture(graph, image.mask) : nullptr;

            // A frame may leave a texture out, as when the pass that draws it is off.
            if (source == nullptr || !(source->owned->desc.flags & RHI::GPUTextureFlag::SRV) || source->owned->desc.sample_count != 1)
            {
                continue;
            }

            const RHI::GPUTextureDesc& source_desc = source->owned->desc;
            const u64 key = GetThumbnailKey(images, index);
            const auto [width, height] = GetThumbnailSize(source_desc.width, source_desc.height);

            const auto existing = g_graphics_thumbnail_sizes.find(key);
            const bool fresh = existing == g_graphics_thumbnail_sizes.end() || existing->second != std::pair(width, height);
            Texture2D* thumbnail = fresh ? CreateThumbnailTexture(key, width, height) : &g_graphics_textures.at(key);

            if (thumbnail == nullptr)
            {
                continue;
            }

            g_graphics_thumbnail_sizes[key] = { width, height };

            StatThumbnailParams params;
            params.source_index = source->texture->texture_index;
            params.target_index = thumbnail->storage_index;
            params.view = static_cast<u32>(image.view);
            params.source_width = source_desc.width;
            params.source_height = source_desc.height;
            params.width = width;
            params.height = height;

            TextureUse uses[3] = { { GetGraphHandle(graph, *source), RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read } };
            u32 use_count = 1;

            if (mask != nullptr)
            {
                params.mask_index = mask->texture->texture_index;
                params.mask_width = mask->owned->desc.width;
                params.mask_height = mask->owned->desc.height;

                uses[use_count++] = { GetGraphHandle(graph, *mask), RHI::GPUTextureLayout::ShaderReadOnly, ResourceUsage::Read };
            }

            // A new texture has nothing to keep, and the pass writes all of it. The import may
            // move the nodes source and mask point into, which are not read past here.
            const TextureHandle target = graph.ImportTexture(
                "StatThumbnail" + std::to_string(key),
                *thumbnail,
                fresh ? RHI::GPUTextureLayout::Undefined : RHI::GPUTextureLayout::ShaderReadOnly,
                RHI::GPUTextureLayout::ShaderReadOnly);

            uses[use_count++] = { target, RHI::GPUTextureLayout::General, ResourceUsage::Write };

            graph.AddComputePass({ { "StatThumbnail", true }, { uses, use_count } }, [pipeline, params = upload.Upload(params), width, height](PassContext& context)
            {
                context.Dispatch({ pipeline, GetGroupCount(width, 8), GetGroupCount(height, 8), 1 }, { params });
            });

            images.SetThumbnail(index, { key, width, height });
        }
    }
}

void AddRequestedReadback(RenderGraph& graph, TextureHandle back_buffer)
{
    ReadbackRequest& request = g_graphics_readback_request;

    if (!request.requested)
    {
        return;
    }

    request.requested = false;

    TextureHandle texture = back_buffer;
    RHI::GPUTextureDesc desc;

    if (request.back_buffer)
    {
        const Vector2i extent = Graphics::GetBackBufferExtent();
        desc = RHI::GPUTextureDesc::Texture2D(BackBufferFormat, static_cast<u32>(extent.x), static_cast<u32>(extent.y), RHI::GPUTextureFlag::RenderTarget | RHI::GPUTextureFlag::TransferSrc);
    }
    else
    {
        const TextureNode* node = FindGraphTexture(graph, request.texture);

        if (node == nullptr || !(node->owned->desc.flags & RHI::GPUTextureFlag::TransferSrc))
        {
            Log::Printf("[Graphics] The frame created no texture %s to read back\n", request.texture.c_str());
            return;
        }

        texture = GetGraphHandle(graph, *node);
        desc = node->owned->desc;
    }

    if (!request.readback.Request(graph, texture, desc))
    {
        Log::Printf("[Graphics] The frame reads back a texture already\n");
    }
}

#if RK_HWRT
void InitializeHWRT()
{
    if (!RHI::GetRHI()->GetAdapter().raytracing_support)
    {
        Log::Warning("[Graphics] HW RT is not available.\n");
        return;
    }

    HWRTState& hwrt = g_graphics_hwrt;

    g_graphics_hwrt_pool.reset(RHI::GetRHI()->CreateMemoryPool(RHI::GPUMemoryPoolDesc::Blocks(RHI::GPUHeapType::Default)));

    RHI::GPUBufferDesc instance_desc = RHI::GPUBufferDesc::UploadBuffer(HWRTInstanceSliceSize * RHI::CONCURRENT_FRAME_COUNT);
    instance_desc.pool = g_graphics_upload_pool.get();

    hwrt.instance_buffer.reset(RHI::GetRHI()->CreateBuffer(instance_desc));
    hwrt.instance_buffer->SetDebugName("HWRTInstances");

    hwrt.top_level_builder.reset(RHI::GetRHI()->CreateAccelerationStructureBuilder(RHI::GPUAccelerationStructureType::TopLevel));
    hwrt.top_level_builder->SetInstances(hwrt.instance_buffer.get(), 0, GRAPHICS_HWRT_MAX_INSTANCES);
    hwrt.top_level = CreateHWRTStorage(g_graphics_hwrt_pool.get(), RHI::GPUAccelerationStructureType::TopLevel, hwrt.top_level_builder->GetSizes(), "HWRTTopLevel");

    // A frame has one top level structure, in the first slot.
    hwrt.top_level_index = 0;
    RHI::GetRHI()->SetAccelerationStructure(hwrt.top_level_index, hwrt.top_level.structure.get());
}

void ShutdownHWRT()
{
    g_graphics_hwrt.instance_buffer.reset();
    g_graphics_hwrt.top_level_index = InvalidResourceIndex;
    g_graphics_hwrt.top_level_builder.reset();
    g_graphics_hwrt.top_level.structure.reset();
    g_graphics_hwrt.top_level.buffer.reset();
    g_graphics_hwrt.top_level.scratch_size = 0;
    g_graphics_hwrt.pending.clear();
    g_graphics_hwrt.bottom_levels.clear();
}

void CreateHWRTBottomLevel(u64 mesh)
{
    HWRTState& hwrt = g_graphics_hwrt;

    hwrt.bottom_levels.erase(mesh);
    hwrt.bottom_levels.emplace(mesh, CreateHWRTStorage(g_graphics_hwrt_pool.get(), RHI::GPUAccelerationStructureType::BottomLevel, CreateHWRTBottomLevelBuilder(g_graphics_meshes.at(mesh))->GetSizes(), "HWRTBottomLevel"));
    hwrt.pending.push_back(mesh);
}

void DestroyHWRTBottomLevel(u64 mesh)
{
    HWRTState& hwrt = g_graphics_hwrt;
    const auto bottom_level = hwrt.bottom_levels.find(mesh);

    if (bottom_level != hwrt.bottom_levels.end())
    {
        hwrt.bottom_levels.erase(bottom_level);
    }

    std::erase(hwrt.pending, mesh);
}

// Builds the bottom levels of the meshes made resident since the last frame, one after the
// other in the scratch memory of the largest.
void AddHWRTBottomLevelPass(RenderGraph& graph)
{
    HWRTState& hwrt = g_graphics_hwrt;
    u64 scratch_size = 0;

    for (const u64 mesh : hwrt.pending)
    {
        scratch_size = (std::max)(scratch_size, hwrt.bottom_levels.at(mesh).scratch_size);
    }

    const BufferHandle scratch = graph.CreateBuffer("HWRTBottomLevelScratch", RHI::GPUBufferDesc::DefaultBuffer(scratch_size, RHI::GPUBufferFlag::Storage));
    const BufferUse use = { scratch, RHI::GPUAccessType::AccelerationStructureBuild, ResourceUsage::Write };

    graph.AddComputePass({ { "HWRTBottomLevel", true }, {}, { &use, 1 } }, [&graph, scratch, meshes = std::exchange(hwrt.pending, {})](PassContext& context)
    {
        RHI::GPUCommandList& command_list = GetPassCommandList(context);
        RHI::GPUBuffer* scratch_buffer = graph.GetState().buffers[scratch.index].buffer;

        for (const u64 mesh : meshes)
        {
            const auto bottom_level = g_graphics_hwrt.bottom_levels.find(mesh);

            if (bottom_level == g_graphics_hwrt.bottom_levels.end())
            {
                continue;
            }

            command_list.BuildAccelerationStructure(CreateHWRTBottomLevelBuilder(g_graphics_meshes.at(mesh)).get(), bottom_level->second.structure.get(), scratch_buffer);

            // The next build reuses the scratch memory, and the top level build reads the
            // structure.
            const RHI::GPUBufferBarrier barriers[] =
            {
                { scratch_buffer, RHI::GPUAccessType::AccelerationStructureBuild, RHI::GPUAccessType::AccelerationStructureBuild },
                { bottom_level->second.buffer.get(), RHI::GPUAccessType::AccelerationStructureBuild, RHI::GPUAccessType::AccelerationStructureRead }
            };

            command_list.Barrier(barriers, 2, nullptr, 0);
        }
    });
}
#endif

Task<StreamingUploader::Upload*> AllocateUpload(u64 size)
{
    return g_graphics_uploader.Allocate(size);
}

u8* GetUploadData(const StreamingUploader::Upload& upload)
{
    return g_graphics_uploader.GetData(upload);
}

bool AddShader(u64 key, const Shader& shader)
{
    return g_graphics_pipelines.AddShader(key, shader);
}

void RemoveShader(u64 key)
{
    g_graphics_pipelines.RemoveShader(key);
}

class GraphicsModule final : public IModule
{
public:
    using IModule::IModule;

    void Init() override
    {
        InitializeGraphics();

        AssetManager& assets = AssetManager::Get();
        assets.RegisterAsset<Mesh>();
        assets.RegisterAsset<Bitmap>();
        assets.RegisterAsset<Shader>();

        Bitmap white;
        white.width = 1;
        white.height = 1;
        white.format = BitmapFormat::RGBA8;
        white.mip_count = 1;
        white.cpu_texels = { 255, 255, 255, 255 };

        RunBlocking(Graphics::CreateTexture(DefaultTextureKey, std::move(white)), JobLane::Main);

        TickScheduler::Register(TickScheduler::Stage::Render, 0, "RenderFrame", TickRenderFrame);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("RenderFrame");

        ShutdownGraphics();
    }
};

DECLARE_MODULE(GraphicsModule);
