#include "Graphics.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <deque>
#include <format>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <Application.h>
#include <Assertion.h>
#include <Asset.h>
#include <CVar.h>
#include <Common/RHI.h>
#include <Hash.h>
#include <Jobs/JobResume.h>
#include <Log.h>
#include <Stats.h>
#include <Window.h>

#include "GraphicsUtils.h"

DECLARE_STAT_GROUP(Graphics, "Graphics");
DECLARE_CYCLE_STAT(Submit, "Submit", Graphics);
DECLARE_CYCLE_STAT(Present, "Present", Graphics);
DECLARE_CYCLE_STAT(FrameWait, "Frame Wait", Graphics);
DECLARE_COUNTER_STAT(Passes, "Passes", Graphics);
DECLARE_COUNTER_STAT(SkippedPasses, "Skipped Passes", Graphics);
DECLARE_COUNTER_STAT(Draws, "Draws", Graphics);
DECLARE_COUNTER_STAT(Dispatches, "Dispatches", Graphics);
DECLARE_COUNTER_STAT(Copies, "Copies", Graphics);
DECLARE_COUNTER_STAT(Barriers, "Barriers", Graphics);
DECLARE_COUNTER_STAT(PipelineBinds, "Pipeline Binds", Graphics);
DECLARE_COUNTER_STAT(CommandLists, "Command Lists", Graphics);
DECLARE_COUNTER_STAT(Submits, "Submits", Graphics);
DECLARE_MEMORY_STAT(UploadBytes, "Upload Bytes", Graphics);
DECLARE_COUNTER_STAT(QueuedUploads, "Queued Uploads", Graphics);
DECLARE_MEMORY_STAT(FrameRingUsed, "Frame Ring Used", Graphics);
DECLARE_COUNTER_STAT(FrameOverflow, "Frame Overflow", Graphics);
DECLARE_COUNTER_STAT(TextureSlots, "Texture Slots", Graphics);
DECLARE_COUNTER_STAT(StorageSlots, "Storage Slots", Graphics);
DECLARE_MEMORY_STAT(ArrayMemory, "Arrays", Graphics);
DECLARE_MEMORY_STAT(ImageMemory, "Images", Graphics);
DECLARE_COUNTER_STAT(LiveResources, "Live Resources", Graphics);

DECLARE_STAT_GROUP(GPU, "GPU");
DECLARE_FLOAT_STAT(GPUFrame, "GPU Frame (ms)", GPU);

namespace Graphics
{
    enum class ResourceKind : u8
    {
        Free,
        Array,
        Image,
        Pipeline,
        Backbuffer
    };

    struct Resource
    {
        ResourceKind kind = ResourceKind::Free;
        u32 generation = 0;
        bool freed = false;

        RHI::GPUBuffer* buffer = nullptr;
        bool mapped = false;

        RHI::GPUTexture* texture = nullptr;
        Image image;

        RHI::GPUGraphicsPipeline* raster = nullptr;
        RHI::GPUComputePipeline* compute = nullptr;

        // An array tracks its last write and the reads that have seen it; an image tracks the
        // access that set its layout, or the reads that share it.
        ResourceAccess last_write = ResourceAccess::Undefined;
        ResourceAccess readers = ResourceAccess::Undefined;
        ResourceAccess state = ResourceAccess::Undefined;

        // The last upload that copies from or to it, and whether the graphics queue has yet
        // to take over what it copied.
        u64 upload_ticket = 0;
        bool uploading = false;

        // The frame ring, or a buffer standing in for it. Free leaves it alone.
        bool frame = false;
    };

    struct IndexPool
    {
        std::vector<bool> used;

        u32 Allocate(u32 count)
        {
            u32 run = 0;
            for (u32 index = 0; index < used.size(); ++index)
            {
                run = used[index] ? 0 : run + 1;
                if (run == count)
                {
                    const u32 first = index + 1 - count;
                    std::fill(used.begin() + first, used.begin() + first + count, true);
                    return first;
                }
            }
            return InvalidResourceIndex;
        }

        void Release(u32 first, u32 count)
        {
            std::fill(used.begin() + first, used.begin() + first + count, false);
        }
    };

    enum class CommandType : u8
    {
        CopyArray,
        CopyArrayToImage,
        CopyImageToArray,
        CopyImage,
        FillArray,
        BeginComputePass,
        BeginRasterPass,
        EndPass,
        SetShader,
        Push,
        SetViewport,
        SetScissor,
        Dispatch,
        DispatchIndirect,
        Draw,
        DrawIndexed,
        DrawIndirect,
        DrawIndexedIndirect
    };

    struct Command
    {
        CommandType type = CommandType::EndPass;
        Handle first;
        Handle second;
        u64 first_offset = 0;
        u64 second_offset = 0;
        u64 size = 0;
        u32 args[6] = {};
    };

    struct Use
    {
        Handle handle;
        ResourceAccess access = ResourceAccess::Undefined;
    };

    struct PassRecord
    {
        u32 label = 0;
        u32 first_use = 0;
        u32 use_count = 0;
        u32 first_color = 0;
        u32 color_count = 0;
        bool has_depth = false;
        DepthAttachment depth;
        u32 render_width = 0;
        u32 render_height = 0;
    };

    struct Recording
    {
        std::vector<Command> commands;
        std::vector<Use> uses;
        std::vector<PassRecord> passes;
        std::vector<ColorAttachment> colors;
        std::vector<u8> push_data;
        std::string labels;
        u32 open_pass = InvalidResourceIndex;
        u32 shader = InvalidResourceIndex;

        // The staging of its own an upload batch frees once it is translated.
        std::vector<Handle> staging;

        void Reset()
        {
            commands.clear();
            uses.clear();
            passes.clear();
            colors.clear();
            push_data.clear();
            labels.clear();
            open_pass = InvalidResourceIndex;
            shader = InvalidResourceIndex;
            staging.clear();
        }
    };

    // Its queries are query and query + 1.
    struct TimedPass
    {
        std::string name;
        bool raster = false;
        u32 draws = 0;
        u32 dispatches = 0;
        u32 query = 0;
        double milliseconds = 0.0;
    };

    struct FrameSlot
    {
        RHI::GPUCommandAllocator* allocator = nullptr;
        std::vector<RHI::GPUCommandList*> lists;
        u32 used = 0;
        u64 value = 0;

        // Set when the GPU stats time the slot's frame, whose own queries are 0 and 1.
        RHI::GPUQueryPool* queries = nullptr;
        u32 query_count = 0;
        bool timing = false;
        std::vector<TimedPass> timed;
    };

    // Released once the graphics timeline reaches value and the upload timeline upload_value.
    struct Release
    {
        u32 index = 0;
        u64 value = 0;
        u64 upload_value = 0;
    };
}

namespace
{
    using namespace Graphics;

    constexpr u32 BackbufferIndex = 0;
    constexpr RHI::GPUFormat BackbufferFormat = RHI::GPUFormat::BGRA8_SRGB;

    struct PipelineFormats
    {
        RHI::GPUFormat colors[MaxColorAttachments] = {};
        u32 color_count = 0;
        RHI::GPUFormat depth = RHI::GPUFormat::Unknown;
    };

    struct PassTarget
    {
        PipelineFormats formats;
        u32 width = 0;
        u32 height = 0;
    };

    struct ShaderPipeline
    {
        PipelineFormats formats;
        Handle handle;
    };

    struct ShaderEntry
    {
        ShaderDesc desc;

        // Bytecode given in place of each stage's asset, by ShaderStage.
        std::span<const u8> code[3];
        std::vector<ShaderPipeline> pipelines;

        // Set when creating a pipeline failed, until the assets reload.
        bool failed = false;

        bool requested = false;
        u32 asset_count = 0;
        AssetId assets[3] = {};
        DelegateHandle reload_handles[3] = {};
    };

    struct StagingRegion
    {
        u64 begin = 0;
        u64 end = 0;
        u64 ticket = 0;
    };

    struct UploadBatch
    {
        RHI::GPUCommandAllocator* allocator = nullptr;
        RHI::GPUCommandList* list = nullptr;
        u64 ticket = 0;
    };

    struct QueuedUpload
    {
        Recording* recording = nullptr;
        u64 ticket = 0;
        u64 bytes = 0;
    };

    // What the graphics queue takes over once its upload is done.
    struct UploadAcquire
    {
        u64 ticket = 0;
        Handle handle;
    };

    struct UploadWaiter
    {
        u64 ticket = 0;
        void* coroutine = nullptr;
    };

    // The copy queue, or the graphics queue when the GPU has none. Uploads gather in the open
    // batch, and a batch's ticket is the value the upload timeline reaches when it is done.
    struct UploadState
    {
        RHI::GPUQueue* queue = nullptr;
        RHI::GPUQueueType queue_type = RHI::GPUQueueType::Graphics;
        RHI::GPUSemaphore* timeline = nullptr;

        Recording* open = nullptr;
        u64 open_bytes = 0;
        u64 next_ticket = 0;
        u64 submitted = 0;
        u64 acquired = 0;

        // The ticket the graphics queue waits for in its next submission, and the last it did.
        u64 wait = 0;
        u64 waited = 0;

        u64 frame_bytes = 0;

        Array<u8> ring;
        std::deque<StagingRegion> regions;

        std::vector<UploadBatch> batches;
        std::deque<QueuedUpload> queued;
        std::deque<UploadAcquire> acquires;
        std::vector<UploadWaiter> waiters;
    };

    // Read when the device starts.
    CVar<bool> CVarCopyQueue("graphics_copy_queue", true);

    // Regions of the frame ring, closed with the value that ends their frame at Present.
    struct FrameRing
    {
        Array<u8> ring;
        std::deque<StagingRegion> regions;
        std::vector<Handle> overflow;
        bool warned = false;
    };

    constexpr u64 OpenFrame = ~0ull;
    constexpr u64 FrameAlignment = 64;

    constexpr u32 QueryCapacity = 2 + 2 * GRAPHICS_MAX_TIMED_PASSES;

    struct DeviceState
    {
        bool initialized = false;

        RHI::GPUQueue* queue = nullptr;
        RHI::GPUSemaphore* timeline = nullptr;
        u64 signaled_value = 0;

        std::vector<Resource> resources;
        std::vector<u32> free_resources;
        std::deque<Release> releases;

        IndexPool textures;
        IndexPool storage;
        RHI::GPUSampler* samplers[static_cast<size_t>(Sampler::Count)] = {};

        FrameSlot frames[FramesInFlight];
        u32 frame_slot = 0;
        std::vector<RHI::GPUCommandList*> pending;

        std::vector<std::unique_ptr<Recording>> recordings;
        std::vector<Recording*> free_recordings;

        RHI::GPUSwapchain* swapchain = nullptr;
        OSWindow* window = nullptr;
        DelegateHandle resize_handle;
        DelegateHandle vsync_handle;
        bool acquired = false;
        bool acquire_submitted = false;
        bool resize_pending = false;
        Vector2i requested_extent;

        std::unordered_map<u64, Image> bitmaps;

        std::vector<RHI::GPUBufferBarrier> buffer_barriers;
        std::vector<RHI::GPUTextureBarrier> texture_barriers;

        UploadState upload;
        FrameRing frame;

        // Nanoseconds per GPU tick, and the bits a timestamp holds.
        double timestamp_period = 0.0;
        u64 timestamp_mask = 0;
        std::vector<u64> timestamps;
    };

    DeviceState g_state;

    // The passes of the last frame the GPU stats timed, those of one name together.
    std::vector<TimedPass> g_pass_timings;

    // Counts the times the device started, for a task that outlives one.
    u32 g_device_epoch = 0;
    Vector2i g_headless_extent(static_cast<i32>(GRAPHICS_HEADLESS_WIDTH), static_cast<i32>(GRAPHICS_HEADLESS_HEIGHT));
    std::unordered_map<u64, u64> g_bitmap_generations;

    // Shaders register as the program starts, before the device exists.
    std::vector<ShaderEntry>& GetShaders()
    {
        static std::vector<ShaderEntry> shaders;
        return shaders;
    }

    bool IsWrite(ResourceAccess access)
    {
        return HasAccess(access, ResourceAccess::CopyDst | ResourceAccess::ComputeReadWrite | ResourceAccess::ColorAttachment | ResourceAccess::DepthAttachment);
    }

    RHI::GPUAccessType GetBufferAccess(ResourceAccess access)
    {
        switch (access)
        {
            case ResourceAccess::CopySrc:          return RHI::GPUAccessType::TransferSrc;
            case ResourceAccess::CopyDst:          return RHI::GPUAccessType::TransferDst;
            case ResourceAccess::ComputeRead:      return RHI::GPUAccessType::ComputeShaderRead;
            case ResourceAccess::ComputeReadWrite: return RHI::GPUAccessType::ComputeShaderReadWrite;
            case ResourceAccess::GraphicsRead:     return RHI::GPUAccessType::GraphicsShaderRead;
            case ResourceAccess::IndexRead:        return RHI::GPUAccessType::IndexRead;
            case ResourceAccess::IndirectRead:     return RHI::GPUAccessType::IndirectArgument;
            default:                               return RHI::GPUAccessType::General;
        }
    }

    RHI::GPUTextureLayout GetLayout(ResourceAccess access)
    {
        switch (access)
        {
            case ResourceAccess::Undefined:        return RHI::GPUTextureLayout::Undefined;
            case ResourceAccess::CopySrc:          return RHI::GPUTextureLayout::TransferSrc;
            case ResourceAccess::CopyDst:          return RHI::GPUTextureLayout::TransferDst;
            case ResourceAccess::ComputeReadWrite: return RHI::GPUTextureLayout::General;
            case ResourceAccess::ColorAttachment:  return RHI::GPUTextureLayout::ColorAttachment;
            case ResourceAccess::DepthAttachment:  return RHI::GPUTextureLayout::DepthAttachment;
            case ResourceAccess::Present:          return RHI::GPUTextureLayout::Present;
            default:                               return RHI::GPUTextureLayout::ShaderReadOnly;
        }
    }

    RHI::GPULoadOp GetLoadOp(LoadOp op)
    {
        switch (op)
        {
            case LoadOp::Load:  return RHI::GPULoadOp::Load;
            case LoadOp::Clear: return RHI::GPULoadOp::Clear;
            default:            return RHI::GPULoadOp::DontCare;
        }
    }

    RHI::GPUStoreOp GetStoreOp(StoreOp op)
    {
        return op == StoreOp::Store ? RHI::GPUStoreOp::Store : RHI::GPUStoreOp::DontCare;
    }

    RHI::GPUHeapType GetHeap(MemoryUsage usage)
    {
        switch (usage)
        {
            case MemoryUsage::HostUpload:   return RHI::GPUHeapType::Upload;
            case MemoryUsage::HostReadback: return RHI::GPUHeapType::Readback;
            default:                        return RHI::GPUHeapType::Default;
        }
    }

    u32 GetMipSize(u32 size, u32 mip)
    {
        return Math::Max(size >> mip, 1u);
    }

    Handle AllocateResource(DeviceState& state, ResourceKind kind)
    {
        u32 index = 0;
        if (!state.free_resources.empty())
        {
            index = state.free_resources.back();
            state.free_resources.pop_back();
        }
        else
        {
            index = static_cast<u32>(state.resources.size());
            state.resources.emplace_back();
        }

        Resource& resource = state.resources[index];
        const u32 generation = resource.generation;
        resource = {};
        resource.generation = generation;
        resource.kind = kind;
        return { index, generation };
    }

    Resource& GetResource(DeviceState& state, Handle handle)
    {
        ensure(handle.index < state.resources.size(), "Graphics: invalid handle");
        Resource& resource = state.resources[handle.index];
        ensure(resource.kind != ResourceKind::Free && resource.generation == handle.generation, "Graphics: stale handle");
        return resource;
    }

    void ReleaseResource(DeviceState& state, u32 index)
    {
        Resource& resource = state.resources[index];

        if (resource.buffer != nullptr)
        {
            if (resource.mapped)
            {
                resource.buffer->Unlock();
            }
            delete resource.buffer;
        }

        if (resource.texture != nullptr)
        {
            if (resource.image.texture_index != InvalidResourceIndex)
            {
                state.textures.Release(resource.image.texture_index, 1);
            }
            if (resource.image.storage_index != InvalidResourceIndex)
            {
                state.storage.Release(resource.image.storage_index, resource.image.mips);
            }
            delete resource.texture;
        }

        delete resource.raster;
        delete resource.compute;

        const u32 generation = resource.generation + 1;
        resource = {};
        resource.generation = generation;
        state.free_resources.push_back(index);
    }

    bool IsTimingGPU()
    {
#if STATS_ENABLED
        return StatGroup_GPU.IsEnabled();
#else
        return false;
#endif
    }

    void ResetFrameSlot(FrameSlot& slot)
    {
        if (slot.used > 0)
        {
            slot.allocator->Reset();
            slot.used = 0;
        }

        if (slot.query_count > 0)
        {
            slot.queries->Reset(0, slot.query_count);
            slot.query_count = 0;
        }
        slot.timing = false;
        slot.timed.clear();
    }

    RHI::GPUCommandList* BeginCommandList(DeviceState& state)
    {
        FrameSlot& slot = state.frames[state.frame_slot];
        if (slot.used == slot.lists.size())
        {
            RHI::GPUCommandList* list = RHI::GetRHI()->CreateCommandList(slot.allocator);
            list->SetDebugName("GraphicsCommandList");
            slot.lists.push_back(list);
        }

        RHI::GPUCommandList* list = slot.lists[slot.used++];
        list->Begin();
        ADD_COUNTER_STAT(CommandLists, 1);

        // The first list of the frame decides whether the frame is timed.
        if (slot.used == 1)
        {
            slot.timing = slot.queries != nullptr && IsTimingGPU();
            if (slot.timing)
            {
                list->WriteTimestamp(slot.queries, 0);
                slot.query_count = 2;
            }
        }
        return list;
    }

    u32 BeginTiming(FrameSlot& slot, RHI::GPUCommandList& list, const char* name, bool raster)
    {
        if (!slot.timing || slot.query_count + 2 > QueryCapacity)
        {
            return InvalidResourceIndex;
        }

        list.WriteTimestamp(slot.queries, slot.query_count);
        slot.timed.push_back({ name, raster, 0, 0, slot.query_count });
        slot.query_count += 2;
        return static_cast<u32>(slot.timed.size() - 1);
    }

    double GetMilliseconds(const DeviceState& state, u32 query)
    {
        const u64 ticks = (state.timestamps[query + 1] - state.timestamps[query]) & state.timestamp_mask;
        return static_cast<double>(ticks) * state.timestamp_period / 1.0e6;
    }

    // Called once the GPU is done with the slot's frame.
    void ReadTimings(DeviceState& state, const FrameSlot& slot)
    {
        if (!slot.timing)
        {
            g_pass_timings.clear();
            return;
        }

        state.timestamps.resize(slot.query_count);
        if (!slot.queries->GetTimestamps(0, slot.query_count, state.timestamps.data()))
        {
            return;
        }

        g_pass_timings.clear();
        for (const TimedPass& pass : slot.timed)
        {
            auto timing = std::ranges::find_if(g_pass_timings, [&pass](const TimedPass& other)
            {
                return other.raster == pass.raster && other.name == pass.name;
            });
            if (timing == g_pass_timings.end())
            {
                g_pass_timings.push_back({ pass.name, pass.raster });
                timing = g_pass_timings.end() - 1;
            }

            timing->draws += pass.draws;
            timing->dispatches += pass.dispatches;
            timing->milliseconds += GetMilliseconds(state, pass.query);
        }

        SET_FLOAT_STAT(GPUFrame, static_cast<float>(GetMilliseconds(state, 0)));
    }

#if STATS_ENABLED
    constexpr StatColumn PassColumns[] =
    {
        { "Name", StatColumnType::Text },
        { "Kind", StatColumnType::Text },
        { "Draws", StatColumnType::Integer },
        { "Dispatches", StatColumnType::Integer },
        { "GPU", StatColumnType::Duration },
    };

    void FillPassTable(StatTableWriter& writer)
    {
        for (const TimedPass& pass : g_pass_timings)
        {
            writer.Text(pass.name);
            writer.Text(pass.raster ? "Raster" : "Compute");
            writer.Number(pass.draws);
            writer.Number(pass.dispatches);
            writer.Number(pass.milliseconds);
            writer.EndRow();
        }
    }
#endif

    void RecordStats(DeviceState& state)
    {
#if STATS_ENABLED
        if (!StatGroup_Graphics.IsEnabled())
        {
            return;
        }

        u64 arrays = 0;
        u64 images = 0;
        i32 live = 0;
        for (const Resource& resource : state.resources)
        {
            if (resource.kind == ResourceKind::Free)
            {
                continue;
            }

            ++live;
            if (resource.kind == ResourceKind::Array && !resource.frame)
            {
                arrays += resource.buffer->GetSize();
            }
            else if (resource.kind == ResourceKind::Image)
            {
                images += resource.texture->GetSize();
            }
        }

        u64 ring = 0;
        for (const StagingRegion& region : state.frame.regions)
        {
            ring += region.end - region.begin;
        }

        SET_MEMORY_STAT(ArrayMemory, arrays);
        SET_MEMORY_STAT(ImageMemory, images);
        ADD_COUNTER_STAT(LiveResources, live);
        SET_MEMORY_STAT(FrameRingUsed, ring);
        ADD_COUNTER_STAT(FrameOverflow, static_cast<i32>(state.frame.overflow.size()));
        SET_MEMORY_STAT(UploadBytes, state.upload.frame_bytes);
        ADD_COUNTER_STAT(QueuedUploads, static_cast<i32>(state.upload.queued.size()));
        ADD_COUNTER_STAT(TextureSlots, static_cast<i32>(std::ranges::count(state.textures.used, true)));
        ADD_COUNTER_STAT(StorageSlots, static_cast<i32>(std::ranges::count(state.storage.used, true)));
#endif
    }

    void Flush(DeviceState& state)
    {
        if (state.pending.empty())
        {
            return;
        }

        const bool with_swapchain = state.acquired && !state.acquire_submitted;
        ++state.signaled_value;

        // Orders the uploads before the commands that use them.
        UploadState& upload = state.upload;
        const bool wait_upload = upload.wait > upload.waited;
        const RHI::GPUSemaphoreSubmit wait = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(upload.timeline, upload.wait);
        upload.waited = Math::Max(upload.waited, upload.wait);

        const RHI::GPUSemaphoreSubmit signal = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(state.timeline, state.signaled_value);
        const RHI::GPUSubmitInfo info = RHI::GPUSubmitInfo::MakeSubmitInfo(
            state.pending.data(),
            static_cast<u32>(state.pending.size()),
            wait_upload ? &wait : nullptr,
            wait_upload ? 1u : 0u,
            &signal,
            1,
            with_swapchain ? state.swapchain : nullptr);

        state.queue->Submit(info);
        state.pending.clear();
        ADD_COUNTER_STAT(Submits, 1);

        if (with_swapchain)
        {
            state.acquire_submitted = true;
        }
    }

    void UpdateBackbufferImage(DeviceState& state)
    {
        const Vector2i extent = state.swapchain->GetBackBufferSize();
        Image& image = state.resources[BackbufferIndex].image;
        image.width = static_cast<u32>(Math::Max(extent.x, 1));
        image.height = static_cast<u32>(Math::Max(extent.y, 1));
        image.format = state.swapchain->GetFormat();
    }

    void ApplyPendingResize(DeviceState& state)
    {
        if (!state.resize_pending || state.acquired)
        {
            return;
        }

        Vector2i extent = state.requested_extent;
        if (state.window != nullptr)
        {
            extent = state.window->GetFramebufferSize();
        }

        if (extent.x <= 0 || extent.y <= 0)
        {
            return;
        }

        state.swapchain->ResizeBackBuffers(static_cast<u32>(extent.x), static_cast<u32>(extent.y));
        UpdateBackbufferImage(state);
        state.resize_pending = false;
    }

    bool AcquireBackbuffer(DeviceState& state)
    {
        if (state.acquired)
        {
            return true;
        }

        ApplyPendingResize(state);

        if (!state.swapchain->AcquireNextBackBuffer())
        {
            state.resize_pending = true;
            ApplyPendingResize(state);
            if (!state.swapchain->AcquireNextBackBuffer())
            {
                Log::Warning("[Graphics] No back buffer to draw to this frame\n");
                return false;
            }
        }

        Resource& backbuffer = state.resources[BackbufferIndex];
        backbuffer.texture = state.swapchain->GetBackBufferTexture();
        backbuffer.state = ResourceAccess::Undefined;
        state.acquired = true;
        state.acquire_submitted = false;
        return true;
    }

    void CreateSwapchain(DeviceState& state)
    {
        RHI::GPUSwapchainDesc desc = {};
        desc.backbuffer_format = BackbufferFormat;
        desc.backbuffer_count = FramesInFlight + 1;
        desc.max_frames_in_flight = FramesInFlight;
        desc.present_mode = RHI::GPUPresentMode::FIFO;

        state.window = Application::Get().GetMainWindow();
        if (state.window != nullptr)
        {
            const Vector2i extent = state.window->GetFramebufferSize();
            desc.backbuffer_width = static_cast<u32>(Math::Max(1, extent.x));
            desc.backbuffer_height = static_cast<u32>(Math::Max(1, extent.y));
            desc.present_mode = RHI::GetPresentMode(state.window->GetVSyncMode());
#if RK_PLATFORM_WINDOWS
            desc.window_platform.hwnd = state.window->GetNativeWindowHandle();
#elif RK_PLATFORM_LINUX
            desc.window_platform.display = state.window->GetNativeWindowSystemHandle();
            desc.window_platform.window = reinterpret_cast<uint64_t>(state.window->GetNativeWindowHandle());
#endif

            state.resize_handle = state.window->on_window_resize_multicast.Add([](Vector2i)
            {
                g_state.resize_pending = true;
            });

            state.vsync_handle = state.window->on_vsync_changed_multicast.Add([](EVSyncMode mode)
            {
                g_state.swapchain->SetPresentMode(RHI::GetPresentMode(mode));
                g_state.resize_pending = true;
            });
        }
        else
        {
            desc.backbuffer_width = static_cast<u32>(Math::Max(1, g_headless_extent.x));
            desc.backbuffer_height = static_cast<u32>(Math::Max(1, g_headless_extent.y));
        }

        state.swapchain = RHI::GetRHI()->CreateSwapchain(desc);
        ensure(state.swapchain != nullptr, "Graphics: could not create the swapchain");
        state.swapchain->SetDebugName("Swapchain");
        state.requested_extent = Vector2i(static_cast<i32>(desc.backbuffer_width), static_cast<i32>(desc.backbuffer_height));
        UpdateBackbufferImage(state);
    }

    void CreateSamplers(DeviceState& state)
    {
        RHI::GPUSamplerDesc descs[static_cast<size_t>(Sampler::Count)] =
        {
            RHI::GPUSamplerDesc::LinearClamp(),
            RHI::GPUSamplerDesc::LinearRepeat(),
            RHI::GPUSamplerDesc::PointClamp(),
            RHI::GPUSamplerDesc::PointClamp(),
            RHI::GPUSamplerDesc::LinearRepeat()
        };

        RHI::GPUSamplerDesc& point_wrap = descs[static_cast<size_t>(Sampler::PointWrap)];
        point_wrap.addressU = RHI::GPUSamplerAddressMode::Repeat;
        point_wrap.addressV = RHI::GPUSamplerAddressMode::Repeat;
        point_wrap.addressW = RHI::GPUSamplerAddressMode::Repeat;

        RHI::GPUSamplerDesc& anisotropic = descs[static_cast<size_t>(Sampler::Anisotropic)];
        anisotropic.anisotropyEnable = true;
        anisotropic.maxAnisotropy = GRAPHICS_MAX_ANISOTROPY;

        for (u32 index = 0; index < static_cast<u32>(Sampler::Count); ++index)
        {
            descs[index].maxLod = 1000.0f;
            state.samplers[index] = RHI::GetRHI()->CreateSampler(descs[index]);
            RHI::GetRHI()->SetSampler(index, state.samplers[index]);
        }
    }

    // Recording

    Recording& GetRecording(Recording* recording)
    {
        ensure(recording != nullptr, "Graphics: the command list was submitted or never created");
        return *recording;
    }

    u64 GetArrayOffset(Handle handle, u64 address)
    {
        return address - GetResource(g_state, handle).buffer->GetVirtualAddress();
    }

    void AddCommand(Recording* recording, const Command& command)
    {
        GetRecording(recording).commands.push_back(command);
    }

    void AddUse(Recording* recording, Handle handle, ResourceAccess access)
    {
        Recording& record = GetRecording(recording);
        ensure(record.open_pass != InvalidResourceIndex, "Graphics: resources are declared inside a pass");
        record.uses.push_back({ handle, access });
    }

    void AddPush(Recording* recording, const void* data, u32 size)
    {
        ensure(size <= PushConstantSize, "Graphics: push constants are at most %u bytes", PushConstantSize);
        Recording& record = GetRecording(recording);

        Command command;
        command.type = CommandType::Push;
        command.first_offset = record.push_data.size();
        command.size = size;

        const u8* bytes = static_cast<const u8*>(data);
        record.push_data.insert(record.push_data.end(), bytes, bytes + size);
        record.commands.push_back(command);
    }

    // Binds the shader when the pass has another bound, then pushes its parameters.
    void AddShader(Recording* recording, u32 shader, ShaderKind kind, const void* parameters, u32 size)
    {
        Recording& record = GetRecording(recording);
        ensure(record.open_pass != InvalidResourceIndex, "Graphics: shaders are used inside a pass");
        ensure(shader < GetShaders().size(), "Graphics: shader %u is not registered", shader);

        const ShaderDesc& desc = GetShaders()[shader].desc;
        ensure(desc.kind == kind, "Graphics: %s is used in a pass of the other kind", desc.name);
        ensure(size == desc.push_size, "Graphics: %s takes %u bytes of parameters, not %u", desc.name, desc.push_size, size);

        if (record.shader != shader)
        {
            record.shader = shader;

            Command command;
            command.type = CommandType::SetShader;
            command.args[0] = shader;
            record.commands.push_back(command);
        }

        if (size > 0)
        {
            AddPush(recording, parameters, size);
        }
    }

    void CheckShader(Recording* recording)
    {
        ensure(GetRecording(recording).shader != InvalidResourceIndex, "Graphics: a shader is set before drawing or dispatching");
    }

    u32 BeginPass(Recording& record, std::string_view name, CommandType type)
    {
        ensure(record.open_pass == InvalidResourceIndex, "Graphics: passes do not nest");

        PassRecord pass;
        pass.label = static_cast<u32>(record.labels.size());
        pass.first_use = static_cast<u32>(record.uses.size());
        record.labels.append(name);
        record.labels.push_back('\0');

        record.open_pass = static_cast<u32>(record.passes.size());
        record.shader = InvalidResourceIndex;
        record.passes.push_back(pass);

        Command command;
        command.type = type;
        command.args[0] = record.open_pass;
        record.commands.push_back(command);
        return record.open_pass;
    }

    void CheckOutsidePass(Recording* recording)
    {
        ensure(GetRecording(recording).open_pass == InvalidResourceIndex, "Graphics: copies are recorded outside passes");
    }

    // Translation

    void TransitionArray(DeviceState& state, Resource& resource, ResourceAccess access)
    {
        if (IsWrite(access))
        {
            const ResourceAccess before = resource.readers != ResourceAccess::Undefined ? resource.readers : resource.last_write;
            if (before != ResourceAccess::Undefined)
            {
                state.buffer_barriers.push_back(RHI::GPUBufferBarrier::MakeBufferBarrier(
                    resource.buffer,
                    GetBufferAccess(before),
                    GetBufferAccess(access)));
            }

            resource.last_write = access;
            resource.readers = ResourceAccess::Undefined;
            return;
        }

        if (resource.last_write != ResourceAccess::Undefined && !HasAccess(resource.readers, access))
        {
            state.buffer_barriers.push_back(RHI::GPUBufferBarrier::MakeBufferBarrier(
                resource.buffer,
                GetBufferAccess(resource.last_write),
                GetBufferAccess(access)));
        }

        resource.readers = resource.readers | access;
    }

    void TransitionImage(DeviceState& state, Resource& resource, ResourceAccess access)
    {
        const RHI::GPUTextureLayout before = GetLayout(resource.state);
        const RHI::GPUTextureLayout after = GetLayout(access);

        if (before == after && !IsWrite(access))
        {
            resource.state = resource.state | access;
            return;
        }

        state.texture_barriers.push_back(RHI::GPUTextureBarrier::MakeTextureBarrier(resource.texture, before, after));
        resource.state = access;
    }

    // Returns null when the handle is the back buffer and there is none this frame.
    Resource* Transition(DeviceState& state, Handle handle, ResourceAccess access)
    {
        Resource& resource = GetResource(state, handle);
        ensure(!resource.freed, "Graphics: a command uses an object after Free");
        ensure(!resource.frame || !IsWrite(access), "Graphics: the GPU only reads frame arrays");

        if (resource.kind == ResourceKind::Backbuffer && !AcquireBackbuffer(state))
        {
            return nullptr;
        }

        if (resource.kind == ResourceKind::Array)
        {
            TransitionArray(state, resource, access);
        }
        else if (access != ResourceAccess::Undefined)
        {
            TransitionImage(state, resource, access);
        }
        return &resource;
    }

    void FlushBarriers(DeviceState& state, RHI::GPUCommandList& list)
    {
        if (state.buffer_barriers.empty() && state.texture_barriers.empty())
        {
            return;
        }

        ADD_COUNTER_STAT(Barriers, static_cast<i32>(state.buffer_barriers.size() + state.texture_barriers.size()));
        list.Barrier(
            state.buffer_barriers.data(),
            static_cast<u32>(state.buffer_barriers.size()),
            state.texture_barriers.data(),
            static_cast<u32>(state.texture_barriers.size()));
        state.buffer_barriers.clear();
        state.texture_barriers.clear();
    }

    bool BeginRasterPass(DeviceState& state, RHI::GPUCommandList& list, const Recording& record, const PassRecord& pass, PassTarget& target)
    {
        target = {};

        RHI::GPUColorAttachment colors[MaxColorAttachments] = {};
        RHI::GPUDepthAttachment depth = {};
        RHI::GPURenderPass render_pass = {};
        bool complete = true;
        u32 width = 0;
        u32 height = 0;

        for (u32 index = 0; index < pass.color_count; ++index)
        {
            const ColorAttachment& attachment = record.colors[pass.first_color + index];
            const Resource* resource = Transition(state, attachment.image.handle, ResourceAccess::ColorAttachment);
            if (resource == nullptr)
            {
                complete = false;
                continue;
            }

            const ClearColor& clear = attachment.clear_value;
            colors[index] = RHI::GPUColorAttachment::MakeColorAttachment(
                resource->texture,
                GetLoadOp(attachment.load),
                GetStoreOp(attachment.store),
                RHI::GPUClearValue::Color(clear.r, clear.g, clear.b, clear.a));
            render_pass.color_attachments[index] = &colors[index];
            target.formats.colors[index] = resource->image.format;

            if (index == 0)
            {
                width = resource->image.width;
                height = resource->image.height;
            }
        }
        render_pass.color_attachment_count = pass.color_count;
        target.formats.color_count = pass.color_count;

        if (pass.has_depth)
        {
            const Resource* resource = Transition(state, pass.depth.image.handle, ResourceAccess::DepthAttachment);
            depth = RHI::GPUDepthAttachment::MakeDepthAttachment(
                resource->texture,
                GetLoadOp(pass.depth.load),
                GetStoreOp(pass.depth.store),
                RHI::GPUClearValue::Depth(pass.depth.clear_depth, pass.depth.clear_stencil));
            render_pass.depth_attachment = &depth;
            target.formats.depth = resource->image.format;

            if (pass.color_count == 0)
            {
                width = resource->image.width;
                height = resource->image.height;
            }
        }

        FlushBarriers(state, list);

        if (!complete)
        {
            return false;
        }

        render_pass.render_width = pass.render_width != 0 ? pass.render_width : width;
        render_pass.render_height = pass.render_height != 0 ? pass.render_height : height;

        target.width = render_pass.render_width;
        target.height = render_pass.render_height;
        list.BeginRenderPass(&render_pass);

        // Flipped, so clip space y points up the screen.
        list.SetViewport(0.0f, static_cast<float>(target.height), static_cast<float>(target.width), -static_cast<float>(target.height), 0.0f, 1.0f);
        list.SetScissor(0, 0, target.width, target.height);
        return true;
    }

    // Shaders

    bool SameFormats(const PipelineFormats& a, const PipelineFormats& b)
    {
        return a.color_count == b.color_count && a.depth == b.depth && std::equal(a.colors, a.colors + a.color_count, b.colors);
    }

    // The asset of a stage, when the stage has a path and no bytecode of its own.
    AssetRef<::Shader> GetShaderAsset(std::span<const u8> code, std::string_view path)
    {
        if (!code.empty() || path.empty())
        {
            return AssetRef<::Shader>();
        }
        return AssetManager::Get().Get<::Shader>({ HashName(path) });
    }

    std::span<const u8> GetShaderCode(std::span<const u8> code, const AssetRef<::Shader>& asset)
    {
        if (!code.empty())
        {
            return code;
        }
        return asset.IsValid() ? std::span<const u8>(asset->bytecode) : std::span<const u8>();
    }

    // The instructions of a SPIR-V module that describe its push constants.
    struct SpirvTypes
    {
        std::unordered_map<u32, std::vector<u32>> types;
        std::unordered_map<u64, std::string> member_names;
        std::unordered_map<u64, u32> member_offsets;
        std::unordered_map<u64, u32> member_majors;
        std::unordered_map<u32, u32> strides;
        u32 push_type = 0;
    };

    constexpr u32 SpirvMagic = 0x07230203;
    constexpr u32 SpirvOpMemberName = 6;
    constexpr u32 SpirvOpTypeInt = 21;
    constexpr u32 SpirvOpTypeFloat = 22;
    constexpr u32 SpirvOpTypeVector = 23;
    constexpr u32 SpirvOpTypeMatrix = 24;
    constexpr u32 SpirvOpTypeStruct = 30;
    constexpr u32 SpirvOpTypePointer = 32;
    constexpr u32 SpirvOpVariable = 59;
    constexpr u32 SpirvOpDecorate = 71;
    constexpr u32 SpirvOpMemberDecorate = 72;
    constexpr u32 SpirvDecorationRowMajor = 4;
    constexpr u32 SpirvDecorationColMajor = 5;
    constexpr u32 SpirvDecorationArrayStride = 6;
    constexpr u32 SpirvDecorationOffset = 35;
    constexpr u32 SpirvStoragePushConstant = 9;
    constexpr u32 SpirvStoragePhysicalStorageBuffer = 5349;

    u64 GetMemberKey(u32 type, u32 member)
    {
        return (static_cast<u64>(type) << 32) | member;
    }

    std::string ReadSpirvString(std::span<const u32> words)
    {
        std::string text;
        for (const u32 word : words)
        {
            for (u32 byte = 0; byte < 4; ++byte)
            {
                const char character = static_cast<char>((word >> (byte * 8)) & 0xFF);
                if (character == '\0')
                {
                    return text;
                }
                text.push_back(character);
            }
        }
        return text;
    }

    bool ReadSpirvTypes(std::span<const u8> code, SpirvTypes& spirv)
    {
        if (code.size() < 20 || code.size() % 4 != 0)
        {
            return false;
        }

        std::vector<u32> words(code.size() / 4);
        std::memcpy(words.data(), code.data(), code.size());
        if (words[0] != SpirvMagic)
        {
            return false;
        }

        for (size_t at = 5; at < words.size();)
        {
            const u32 count = words[at] >> 16;
            const u32 opcode = words[at] & 0xFFFF;
            if (count == 0 || at + count > words.size())
            {
                return false;
            }

            const std::span<const u32> operands(words.data() + at + 1, count - 1);
            if (opcode == SpirvOpMemberName && operands.size() >= 3)
            {
                spirv.member_names[GetMemberKey(operands[0], operands[1])] = ReadSpirvString(operands.subspan(2));
            }
            else if (opcode == SpirvOpMemberDecorate && operands.size() >= 4 && operands[2] == SpirvDecorationOffset)
            {
                spirv.member_offsets[GetMemberKey(operands[0], operands[1])] = operands[3];
            }
            else if (opcode == SpirvOpMemberDecorate && operands.size() >= 3 && (operands[2] == SpirvDecorationRowMajor || operands[2] == SpirvDecorationColMajor))
            {
                spirv.member_majors[GetMemberKey(operands[0], operands[1])] = operands[2];
            }
            else if (opcode == SpirvOpDecorate && operands.size() >= 3 && operands[1] == SpirvDecorationArrayStride)
            {
                spirv.strides[operands[0]] = operands[2];
            }
            else if (opcode == SpirvOpVariable && operands.size() >= 3 && operands[2] == SpirvStoragePushConstant)
            {
                spirv.push_type = operands[0];
            }
            else if ((opcode >= SpirvOpTypeInt && opcode <= SpirvOpTypeMatrix) || opcode == SpirvOpTypeStruct || opcode == SpirvOpTypePointer)
            {
                if (!operands.empty())
                {
                    std::vector<u32>& type = spirv.types[operands[0]];
                    type.assign(1, opcode);
                    type.insert(type.end(), operands.begin() + 1, operands.end());
                }
            }

            at += count;
        }
        return true;
    }

    // The instruction of a type, as its opcode and then its operands after the id.
    const std::vector<u32>* FindSpirvType(const SpirvTypes& spirv, u32 id)
    {
        const auto iterator = spirv.types.find(id);
        return iterator != spirv.types.end() ? &iterator->second : nullptr;
    }

    bool IsSpirvInt32(const SpirvTypes& spirv, u32 id)
    {
        const std::vector<u32>* type = FindSpirvType(spirv, id);
        return type != nullptr && (*type)[0] == SpirvOpTypeInt && type->size() >= 2 && (*type)[1] == 32;
    }

    bool GetSpirvParameterType(const SpirvTypes& spirv, u32 id, ShaderParameterType& result)
    {
        const std::vector<u32>* type = FindSpirvType(spirv, id);
        if (type == nullptr)
        {
            return false;
        }

        const std::vector<u32>& words = *type;
        if (words[0] == SpirvOpTypeInt && words.size() >= 3)
        {
            if (words[1] == 32)
            {
                result = words[2] != 0 ? ShaderParameterType::I32 : ShaderParameterType::U32;
                return true;
            }
            if (words[1] == 64 && words[2] == 0)
            {
                result = ShaderParameterType::U64;
                return true;
            }
        }
        else if (words[0] == SpirvOpTypeFloat && words.size() >= 2 && words[1] == 32)
        {
            result = ShaderParameterType::Float;
            return true;
        }
        else if (words[0] == SpirvOpTypeVector && words.size() >= 3 && words[2] >= 2 && words[2] <= 4)
        {
            ShaderParameterType component = ShaderParameterType::U32;
            if (GetSpirvParameterType(spirv, words[1], component) && component == ShaderParameterType::Float)
            {
                result = static_cast<ShaderParameterType>(static_cast<u32>(ShaderParameterType::Float2) + words[2] - 2);
                return true;
            }
        }
        else if (words[0] == SpirvOpTypeMatrix && words.size() >= 3 && words[2] == 4)
        {
            ShaderParameterType column = ShaderParameterType::U32;
            if (GetSpirvParameterType(spirv, words[1], column) && column == ShaderParameterType::Float4)
            {
                result = ShaderParameterType::Float4x4;
                return true;
            }
        }
        else if (words[0] == SpirvOpTypePointer && words.size() >= 3 && words[1] == SpirvStoragePhysicalStorageBuffer)
        {
            result = ShaderParameterType::Pointer;
            return true;
        }
        else if (words[0] == SpirvOpTypeStruct && words.size() == 3 && IsSpirvInt32(spirv, words[1]) && IsSpirvInt32(spirv, words[2]))
        {
            result = ShaderParameterType::TextureReference;
            return true;
        }
        return false;
    }

    const char* GetParameterTypeName(ShaderParameterType type)
    {
        constexpr const char* names[] = { "a pointer", "a ShaderTextureReference", "uint", "int", "uint64_t", "float", "float2", "float3", "float4", "float4x4" };
        return names[static_cast<u32>(type)];
    }

    // Returns how the push constants of a stage differ from the parameters, or nothing when
    // they match, or when the stage has none.
    std::string CheckParameters(std::span<const u8> code, std::span<const ShaderParameter> parameters)
    {
        SpirvTypes spirv;
        if (!ReadSpirvTypes(code, spirv))
        {
            return "the bytecode is not SPIR-V";
        }
        if (spirv.push_type == 0)
        {
            return {};
        }

        const std::vector<u32>* pointer = FindSpirvType(spirv, spirv.push_type);
        const std::vector<u32>* block = pointer != nullptr && (*pointer)[0] == SpirvOpTypePointer && pointer->size() >= 3 ? FindSpirvType(spirv, (*pointer)[2]) : nullptr;
        if (block == nullptr || (*block)[0] != SpirvOpTypeStruct)
        {
            return "the push constants are not a struct";
        }

        const u32 block_id = (*pointer)[2];
        const size_t count = block->size() - 1;
        if (count != parameters.size())
        {
            return std::format("the shader declares {} parameters, and C++ {}", count, parameters.size());
        }

        for (u32 member = 0; member < count; ++member)
        {
            const ShaderParameter& parameter = parameters[member];
            const u64 key = GetMemberKey(block_id, member);

            const auto name = spirv.member_names.find(key);
            if (name != spirv.member_names.end() && name->second != parameter.name)
            {
                return std::format("parameter {} is {} in C++, and {} in the shader", member, parameter.name, name->second);
            }

            const u32 type_id = (*block)[member + 1];
            ShaderParameterType type = ShaderParameterType::U32;
            if (!GetSpirvParameterType(spirv, type_id, type))
            {
                return std::format("{} is {} in C++, and of a type no parameter has in the shader", parameter.name, GetParameterTypeName(parameter.type));
            }
            if (type != parameter.type)
            {
                return std::format("{} is {} in C++, and {} in the shader", parameter.name, GetParameterTypeName(parameter.type), GetParameterTypeName(type));
            }

            // SPIR-V stores the rows of an HLSL matrix as its columns, so HLSL's column-major
            // packing is RowMajor here.
            const auto major = spirv.member_majors.find(key);
            if (type == ShaderParameterType::Float4x4 && major != spirv.member_majors.end() && major->second != SpirvDecorationRowMajor)
            {
                return std::format("{} is row_major in the shader, and C++ packs it column_major", parameter.name);
            }

            const auto offset = spirv.member_offsets.find(key);
            if (offset != spirv.member_offsets.end() && offset->second != parameter.offset)
            {
                return std::format("{} is at byte {} in C++, and at {} in the shader", parameter.name, parameter.offset, offset->second);
            }

            const auto stride = spirv.strides.find(type_id);
            if (type == ShaderParameterType::Pointer && stride != spirv.strides.end() && stride->second != parameter.stride)
            {
                return std::format("{} has elements of {} bytes in C++, and of {} in the shader", parameter.name, parameter.stride, stride->second);
            }
        }
        return {};
    }

    // A stage whose push constants differ from the parameters fails the shader until it reloads.
    bool CheckStageParameters(ShaderEntry& entry, std::span<const u8> code, const char* stage)
    {
        const std::string mismatch = CheckParameters(code, entry.desc.parameters);
        if (mismatch.empty())
        {
            return true;
        }

        entry.failed = true;
        Log::Error("[Graphics] The %s stage of %s does not match its parameters: %s\n", stage, entry.desc.name, mismatch.c_str());
        return false;
    }

    RHI::GPUShader* CreateStage(std::span<const u8> code, RHI::GPUShaderStageFlag::Bits stage)
    {
        return RHI::GetRHI()->CreateShader(RHI::GPUShaderDesc::MakeShaderDesc(code.data(), code.size(), stage));
    }

    Handle AddPipelineResource(DeviceState& state, RHI::GPUGraphicsPipeline* raster, RHI::GPUComputePipeline* compute, const char* name)
    {
        if (name != nullptr)
        {
            if (raster != nullptr)
            {
                raster->SetDebugName(name);
            }
            if (compute != nullptr)
            {
                compute->SetDebugName(name);
            }
        }

        const Handle handle = AllocateResource(state, ResourceKind::Pipeline);
        state.resources[handle.index].raster = raster;
        state.resources[handle.index].compute = compute;
        return handle;
    }

    Handle CreateComputePipeline(DeviceState& state, ShaderEntry& entry)
    {
        const ShaderDesc& desc = entry.desc;
        const std::span<const u8> compute_code = entry.code[static_cast<u32>(ShaderStage::Compute)];
        const AssetRef<::Shader> asset = GetShaderAsset(compute_code, desc.compute);
        const std::span<const u8> code = GetShaderCode(compute_code, asset);
        if (code.empty() || !CheckStageParameters(entry, code, "compute"))
        {
            return {};
        }

        std::unique_ptr<RHI::GPUShader> shader(CreateStage(code, RHI::GPUShaderStageFlag::Compute));
        RHI::GPUComputePipeline* compute = shader != nullptr
            ? RHI::GetRHI()->CreateComputePipeline(RHI::GPUComputePipelineDesc::MakeComputePipelineDesc(shader.get()))
            : nullptr;
        if (compute == nullptr)
        {
            entry.failed = true;
            Log::Error("[Graphics] Could not create the pipeline of %s\n", desc.name);
            return {};
        }

        return AddPipelineResource(state, nullptr, compute, desc.name);
    }

    RHI::GPUColorBlend GetColorBlend(Blend blend)
    {
        RHI::GPUColorBlend result;
        result.blend_enable = blend != Blend::Opaque;
        switch (blend)
        {
        case Blend::Opaque:
            break;
        case Blend::Alpha:
            result.src_blend_factor_color = RHI::GPUBlendFactor::SrcAlpha;
            result.dst_blend_factor_color = RHI::GPUBlendFactor::OneMinusSrcAlpha;
            break;
        case Blend::Additive:
            result.dst_blend_factor_color = RHI::GPUBlendFactor::One;
            result.dst_blend_factor_alpha = RHI::GPUBlendFactor::One;
            break;
        case Blend::Multiply:
            result.src_blend_factor_color = RHI::GPUBlendFactor::Zero;
            result.dst_blend_factor_color = RHI::GPUBlendFactor::SrcColor;
            result.src_blend_factor_alpha = RHI::GPUBlendFactor::Zero;
            result.dst_blend_factor_alpha = RHI::GPUBlendFactor::SrcAlpha;
            break;
        }
        return result;
    }

    Handle CreateRasterPipeline(DeviceState& state, ShaderEntry& entry, const PipelineFormats& formats)
    {
        const ShaderDesc& desc = entry.desc;
        const std::span<const u8> vertex_override = entry.code[static_cast<u32>(ShaderStage::Vertex)];
        const std::span<const u8> fragment_override = entry.code[static_cast<u32>(ShaderStage::Fragment)];
        const AssetRef<::Shader> vertex_asset = GetShaderAsset(vertex_override, desc.vertex);
        const AssetRef<::Shader> fragment_asset = GetShaderAsset(fragment_override, desc.fragment);
        const std::span<const u8> vertex_code = GetShaderCode(vertex_override, vertex_asset);
        const std::span<const u8> fragment_code = GetShaderCode(fragment_override, fragment_asset);

        const bool has_fragment = !desc.fragment.empty() || !fragment_override.empty();
        if (vertex_code.empty() || (has_fragment && fragment_code.empty()))
        {
            return {};
        }
        if (!CheckStageParameters(entry, vertex_code, "vertex") || (has_fragment && !CheckStageParameters(entry, fragment_code, "fragment")))
        {
            return {};
        }

        std::unique_ptr<RHI::GPUShader> vertex(CreateStage(vertex_code, RHI::GPUShaderStageFlag::Vertex));
        std::unique_ptr<RHI::GPUShader> fragment;
        if (has_fragment)
        {
            fragment.reset(CreateStage(fragment_code, RHI::GPUShaderStageFlag::Fragment));
        }

        RHI::GPUGraphicsPipelineDesc pipeline_desc = {};
        pipeline_desc.vertex_shader = vertex.get();
        pipeline_desc.fragment_shader = fragment.get();
        pipeline_desc.topology = desc.topology;
        pipeline_desc.cull_mode = desc.cull;
        pipeline_desc.front_face = desc.front_face;
        pipeline_desc.polygon_mode = RHI::GPUPolygonMode::Fill;
        pipeline_desc.color_format_count = formats.color_count;
        for (u32 index = 0; index < formats.color_count; ++index)
        {
            pipeline_desc.color_formats[index] = formats.colors[index];
        }
        pipeline_desc.depth_format = formats.depth;
        pipeline_desc.depth_compare_op = desc.depth_compare;
        pipeline_desc.depth_test_enable = desc.depth_test;
        pipeline_desc.depth_write_enable = desc.depth_write;
        for (u32 index = 0; index < formats.color_count; ++index)
        {
            pipeline_desc.color_blends[index] = GetColorBlend(desc.blend[index]);
        }

        RHI::GPUGraphicsPipeline* raster = vertex != nullptr && (!has_fragment || fragment != nullptr)
            ? RHI::GetRHI()->CreateGraphicsPipeline(pipeline_desc)
            : nullptr;
        if (raster == nullptr)
        {
            entry.failed = true;
            Log::Error("[Graphics] Could not create the pipeline of %s\n", desc.name);
            return {};
        }

        return AddPipelineResource(state, raster, nullptr, desc.name);
    }

    // Sets what the shader declares, and leaves the pass's current viewport and scissor otherwise.
    void SetShaderViewport(RHI::GPUCommandList& list, const ShaderDesc& desc)
    {
        const ShaderViewport& viewport = desc.viewport;
        if (viewport.width != 0.0f && viewport.height != 0.0f)
        {
            // Flipped, so clip space y points up the screen.
            list.SetViewport(viewport.x, viewport.y + viewport.height, viewport.width, -viewport.height, viewport.min_depth, viewport.max_depth);
        }

        const ShaderScissor& scissor = desc.scissor;
        if (scissor.width != 0 && scissor.height != 0)
        {
            list.SetScissor(scissor.x, scissor.y, scissor.width, scissor.height);
        }
    }

    // Returns false while the shader's assets load, or when its pipeline failed.
    bool BindShader(DeviceState& state, RHI::GPUCommandList& list, u32 shader, const PassTarget* target)
    {
        ShaderEntry& entry = GetShaders()[shader];
        if (entry.failed)
        {
            return false;
        }

        const PipelineFormats formats = target != nullptr ? target->formats : PipelineFormats();
        Handle handle;
        for (const ShaderPipeline& pipeline : entry.pipelines)
        {
            if (SameFormats(pipeline.formats, formats))
            {
                handle = pipeline.handle;
                break;
            }
        }

        if (handle.index == InvalidResourceIndex)
        {
            handle = target != nullptr ? CreateRasterPipeline(state, entry, formats) : CreateComputePipeline(state, entry);
            if (handle.index == InvalidResourceIndex)
            {
                return false;
            }
            entry.pipelines.push_back({ formats, handle });
        }

        const Resource& pipeline = GetResource(state, handle);
        if (target != nullptr)
        {
            list.SetGraphicsPipeline(pipeline.raster);
            SetShaderViewport(list, entry.desc);
        }
        else
        {
            list.SetComputePipeline(pipeline.compute);
        }
        return true;
    }

    void DropPipelines(ShaderEntry& entry)
    {
        if (g_state.initialized)
        {
            Device device;
            for (const ShaderPipeline& pipeline : entry.pipelines)
            {
                Free(device, pipeline.handle);
            }
        }

        entry.pipelines.clear();
        entry.failed = false;
    }

    // Pins and loads the assets of each shader once they are in the manifest.
    void RequestShaderAssets()
    {
        AssetManager& assets = AssetManager::Get();
        std::vector<ShaderEntry>& shaders = GetShaders();

        for (u32 index = 0; index < shaders.size(); ++index)
        {
            ShaderEntry& entry = shaders[index];
            if (entry.requested)
            {
                continue;
            }

            const ShaderDesc& desc = entry.desc;
            const std::pair<std::string_view, std::span<const u8>> stages[] =
            {
                { desc.vertex, entry.code[static_cast<u32>(ShaderStage::Vertex)] },
                { desc.fragment, entry.code[static_cast<u32>(ShaderStage::Fragment)] },
                { desc.compute, entry.code[static_cast<u32>(ShaderStage::Compute)] }
            };

            entry.asset_count = 0;
            bool missing = false;
            for (const auto& [path, code] : stages)
            {
                if (!path.empty() && code.empty())
                {
                    const AssetId id = HashName(path);
                    missing = missing || !assets.Exists(id);
                    entry.assets[entry.asset_count++] = id;
                }
            }

            if (missing)
            {
                entry.asset_count = 0;
                continue;
            }

            for (u32 slot = 0; slot < entry.asset_count; ++slot)
            {
                const AssetId id = entry.assets[slot];
                assets.Pin(id);
                assets.LoadInBackground(id);
                entry.reload_handles[slot] = assets.OnReloaded(id).Add([index](AssetId)
                {
                    DropPipelines(GetShaders()[index]);
                });
            }
            entry.requested = true;
        }
    }

    void ReleaseShaders()
    {
        AssetManager& assets = AssetManager::Get();
        for (ShaderEntry& entry : GetShaders())
        {
            DropPipelines(entry);

            // The asset manager may have shut down first.
            for (u32 slot = 0; slot < entry.asset_count; ++slot)
            {
                const AssetId id = entry.assets[slot];
                if (assets.Exists(id))
                {
                    assets.OnReloaded(id).Remove(entry.reload_handles[slot]);
                    assets.Unpin(id);
                }
            }

            entry.asset_count = 0;
            entry.requested = false;
        }
    }

    bool UsesShader(CommandType type)
    {
        switch (type)
        {
            case CommandType::Push:
            case CommandType::Dispatch:
            case CommandType::DispatchIndirect:
            case CommandType::Draw:
            case CommandType::DrawIndexed:
            case CommandType::DrawIndirect:
            case CommandType::DrawIndexedIndirect:
                return true;
            default:
                return false;
        }
    }

    void CountCommand(FrameSlot& slot, u32 timed, CommandType type)
    {
        switch (type)
        {
            case CommandType::CopyArray:
            case CommandType::CopyArrayToImage:
            case CommandType::CopyImageToArray:
            case CommandType::CopyImage:
            case CommandType::FillArray:
            {
                ADD_COUNTER_STAT(Copies, 1);
                break;
            }
            case CommandType::BeginComputePass:
            case CommandType::BeginRasterPass:
            {
                ADD_COUNTER_STAT(Passes, 1);
                break;
            }
            case CommandType::Dispatch:
            case CommandType::DispatchIndirect:
            {
                ADD_COUNTER_STAT(Dispatches, 1);
                if (timed != InvalidResourceIndex)
                {
                    ++slot.timed[timed].dispatches;
                }
                break;
            }
            case CommandType::Draw:
            case CommandType::DrawIndexed:
            case CommandType::DrawIndirect:
            case CommandType::DrawIndexedIndirect:
            {
                ADD_COUNTER_STAT(Draws, 1);
                if (timed != InvalidResourceIndex)
                {
                    ++slot.timed[timed].draws;
                }
                break;
            }
            default:
            {
                break;
            }
        }
    }

    void Translate(DeviceState& state, RHI::GPUCommandList& list, const Recording& record)
    {
        ensure(record.open_pass == InvalidResourceIndex, "Graphics: a pass was not ended before Submit");

        FrameSlot& slot = state.frames[state.frame_slot];
        PassTarget target;
        bool raster = false;
        bool skipping = false;
        bool shader_bound = false;
        u32 timed = InvalidResourceIndex;

        for (const Command& command : record.commands)
        {
            if ((skipping && command.type != CommandType::EndPass) || (!shader_bound && UsesShader(command.type)))
            {
                continue;
            }

            CountCommand(slot, timed, command.type);

            switch (command.type)
            {
                case CommandType::CopyArray:
                {
                    Resource* src = Transition(state, command.first, ResourceAccess::CopySrc);
                    Resource* dst = Transition(state, command.second, ResourceAccess::CopyDst);
                    FlushBarriers(state, list);
                    list.CopyBufferToBuffer(src->buffer, dst->buffer, command.size, command.first_offset, command.second_offset);
                    break;
                }
                case CommandType::CopyArrayToImage:
                {
                    Resource* src = Transition(state, command.first, ResourceAccess::CopySrc);
                    Resource* dst = Transition(state, command.second, ResourceAccess::CopyDst);
                    FlushBarriers(state, list);
                    if (dst != nullptr)
                    {
                        const u32 mip = command.args[0];
                        list.CopyBufferToTexture(src->buffer, command.first_offset, dst->texture,
                            GetMipSize(dst->image.width, mip), GetMipSize(dst->image.height, mip), mip, command.args[1]);
                    }
                    break;
                }
                case CommandType::CopyImageToArray:
                {
                    Resource* src = Transition(state, command.first, ResourceAccess::CopySrc);
                    Resource* dst = Transition(state, command.second, ResourceAccess::CopyDst);
                    FlushBarriers(state, list);
                    if (src != nullptr)
                    {
                        const u32 mip = command.args[0];
                        list.CopyTextureToBuffer(src->texture, GetMipSize(src->image.width, mip), GetMipSize(src->image.height, mip),
                            mip, command.args[1], dst->buffer, command.second_offset);
                    }
                    break;
                }
                case CommandType::CopyImage:
                {
                    Resource* src = Transition(state, command.first, ResourceAccess::CopySrc);
                    Resource* dst = Transition(state, command.second, ResourceAccess::CopyDst);
                    FlushBarriers(state, list);
                    if (src != nullptr && dst != nullptr)
                    {
                        list.CopyTextureToTexture(src->texture, dst->texture,
                            Math::Min(src->image.width, dst->image.width), Math::Min(src->image.height, dst->image.height));
                    }
                    break;
                }
                case CommandType::FillArray:
                {
                    Resource* dst = Transition(state, command.first, ResourceAccess::CopyDst);
                    FlushBarriers(state, list);
                    list.FillBuffer(dst->buffer, command.size, command.first_offset, command.args[0]);
                    break;
                }
                case CommandType::BeginComputePass:
                case CommandType::BeginRasterPass:
                {
                    const PassRecord& pass = record.passes[command.args[0]];
                    list.BeginLabel(record.labels.c_str() + pass.label);

                    for (u32 index = 0; index < pass.use_count; ++index)
                    {
                        const Use& use = record.uses[pass.first_use + index];
                        Transition(state, use.handle, use.access);
                    }

                    raster = command.type == CommandType::BeginRasterPass;
                    shader_bound = false;
                    timed = BeginTiming(slot, list, record.labels.c_str() + pass.label, raster);
                    if (raster)
                    {
                        skipping = !BeginRasterPass(state, list, record, pass, target);
                        if (skipping)
                        {
                            ADD_COUNTER_STAT(SkippedPasses, 1);
                        }
                    }
                    else
                    {
                        FlushBarriers(state, list);
                    }
                    break;
                }
                case CommandType::EndPass:
                {
                    if (raster && !skipping)
                    {
                        list.EndRenderPass();
                    }
                    if (timed != InvalidResourceIndex)
                    {
                        list.WriteTimestamp(slot.queries, slot.timed[timed].query + 1);
                        timed = InvalidResourceIndex;
                    }
                    list.EndLabel();
                    raster = false;
                    skipping = false;
                    break;
                }
                case CommandType::SetShader:
                {
                    shader_bound = BindShader(state, list, command.args[0], raster ? &target : nullptr);
                    if (shader_bound)
                    {
                        ADD_COUNTER_STAT(PipelineBinds, 1);
                    }
                    break;
                }
                case CommandType::Push:
                {
                    list.SetPushConstants(record.push_data.data() + command.first_offset, static_cast<u32>(command.size));
                    break;
                }
                case CommandType::SetViewport:
                {
                    const float y = std::bit_cast<float>(command.args[1]);
                    const float height = std::bit_cast<float>(command.args[3]);
                    list.SetViewport(
                        std::bit_cast<float>(command.args[0]),
                        y + height,
                        std::bit_cast<float>(command.args[2]),
                        -height,
                        std::bit_cast<float>(command.args[4]),
                        std::bit_cast<float>(command.args[5]));
                    break;
                }
                case CommandType::SetScissor:
                {
                    list.SetScissor(static_cast<i32>(command.args[0]), static_cast<i32>(command.args[1]), command.args[2], command.args[3]);
                    break;
                }
                case CommandType::Dispatch:
                {
                    list.Dispatch(command.args[0], command.args[1], command.args[2]);
                    break;
                }
                case CommandType::DispatchIndirect:
                {
                    list.DispatchIndirect(GetResource(state, command.second).buffer, command.second_offset);
                    break;
                }
                case CommandType::Draw:
                {
                    list.Draw(command.args[0], command.args[1], command.args[2], command.args[3]);
                    break;
                }
                case CommandType::DrawIndexed:
                {
                    list.SetIndexBuffer(GetResource(state, command.first).buffer, command.first_offset);
                    list.DrawIndexed(command.args[0], command.args[1], command.args[2], static_cast<i32>(command.args[3]), command.args[4]);
                    break;
                }
                case CommandType::DrawIndirect:
                {
                    list.DrawIndirect(GetResource(state, command.second).buffer, command.second_offset, command.args[0]);
                    break;
                }
                case CommandType::DrawIndexedIndirect:
                {
                    list.SetIndexBuffer(GetResource(state, command.first).buffer, command.first_offset);
                    list.DrawIndexedIndirect(GetResource(state, command.second).buffer, command.second_offset, command.args[0]);
                    break;
                }
            }
        }
    }

    Recording* TakeRecording(DeviceState& state)
    {
        if (state.free_recordings.empty())
        {
            state.recordings.push_back(std::make_unique<Recording>());
            return state.recordings.back().get();
        }

        Recording* recording = state.free_recordings.back();
        state.free_recordings.pop_back();
        return recording;
    }

    // Uploads

    u64 AlignOffset(u64 offset, u64 alignment)
    {
        return (offset + alignment - 1) / alignment * alignment;
    }

    void ReclaimRegions(std::deque<StagingRegion>& regions, u64 completed)
    {
        while (!regions.empty() && regions.front().ticket <= completed)
        {
            regions.pop_front();
        }
    }

    void ReclaimStaging(UploadState& upload)
    {
        ReclaimRegions(upload.regions, upload.timeline->GetValue());
    }

    // Finds room after the regions still in use, which run from the first to the last and may
    // wrap around the end of the ring.
    bool AllocateRing(u64 capacity, const std::deque<StagingRegion>& regions, u64 size, u64 alignment, u64& offset)
    {
        if (regions.empty())
        {
            offset = 0;
            return size <= capacity;
        }

        const StagingRegion& first = regions.front();
        const StagingRegion& last = regions.back();
        const u64 head = AlignOffset(last.end, alignment);
        const bool wrapped = last.begin < first.begin;

        if (!wrapped && head + size <= capacity)
        {
            offset = head;
            return true;
        }
        if (!wrapped && size <= first.begin)
        {
            offset = 0;
            return true;
        }
        if (wrapped && head + size <= first.begin)
        {
            offset = head;
            return true;
        }
        return false;
    }

    Resource* FindLiveResource(DeviceState& state, Handle handle)
    {
        if (handle.index >= state.resources.size())
        {
            return nullptr;
        }

        Resource& resource = state.resources[handle.index];
        return resource.kind != ResourceKind::Free && resource.generation == handle.generation ? &resource : nullptr;
    }

    // Frame arrays

    Array<u8> MallocFrame(DeviceState& state, u64 size)
    {
        FrameRing& frame = state.frame;
        Device device;
        if (!frame.ring.IsValid())
        {
            frame.ring = MallocBytes(device, GRAPHICS_FRAME_RING_SIZE, MemoryUsage::HostUpload, "GraphicsFrameRing");
            if (frame.ring.IsValid())
            {
                GetResource(state, frame.ring.handle).frame = true;
            }
        }

        ReclaimRegions(frame.regions, state.timeline->GetValue());

        u64 offset = 0;
        if (frame.ring.IsValid() && AllocateRing(frame.ring.count, frame.regions, size, FrameAlignment, offset))
        {
            if (!frame.regions.empty() && frame.regions.back().ticket == OpenFrame && offset >= frame.regions.back().end)
            {
                frame.regions.back().end = offset + size;
            }
            else
            {
                frame.regions.push_back({ offset, offset + size, OpenFrame });
            }
            return { frame.ring.handle, frame.ring.address + offset, size, frame.ring.host + offset };
        }

        if (!frame.warned)
        {
            Log::Warning("[Graphics] The frame ring is full, so frame arrays get buffers of their own\n");
            frame.warned = true;
        }

        const Array<u8> overflow = MallocBytes(device, size, MemoryUsage::HostUpload, "GraphicsFrameOverflow");
        if (overflow.IsValid())
        {
            GetResource(state, overflow.handle).frame = true;
            frame.overflow.push_back(overflow.handle);
        }
        return overflow;
    }

    // Closes the frame's regions and makes its arrays stale.
    void EndFrame(DeviceState& state)
    {
        FrameRing& frame = state.frame;
        for (auto region = frame.regions.rbegin(); region != frame.regions.rend() && region->ticket == OpenFrame; ++region)
        {
            region->ticket = state.signaled_value;
        }

        if (frame.ring.IsValid())
        {
            Resource& ring = GetResource(state, frame.ring.handle);
            ++ring.generation;
            frame.ring.handle.generation = ring.generation;
        }

        for (const Handle handle : frame.overflow)
        {
            Resource& resource = GetResource(state, handle);
            ++resource.generation;
            resource.freed = true;
            state.releases.push_back({ handle.index, state.signaled_value, resource.upload_ticket });
        }
        frame.overflow.clear();
    }

    // Upload batches

    void CloseUploads(UploadState& upload)
    {
        if (upload.open == nullptr)
        {
            return;
        }

        upload.queued.push_back({ upload.open, upload.next_ticket, upload.open_bytes });
        upload.open = nullptr;
        upload.open_bytes = 0;
    }

    // The batch the next copy into the resource goes in. A batch closes once it holds a frame's
    // budget, between resources, so the mips of an image stay together.
    u64 OpenUploads(DeviceState& state, Resource& resource)
    {
        UploadState& upload = state.upload;
        if (upload.open != nullptr && !resource.uploading && upload.open_bytes >= GRAPHICS_UPLOAD_BUDGET)
        {
            CloseUploads(upload);
        }

        if (upload.open == nullptr)
        {
            upload.open = TakeRecording(state);
            ++upload.next_ticket;
        }
        return upload.next_ticket;
    }

    // Copies bytes into the ring, or into staging of the batch's own when the ring is full.
    Handle StageUpload(DeviceState& state, std::span<const u8> bytes, u64 ticket, u64& offset)
    {
        UploadState& upload = state.upload;
        Device device;
        if (!upload.ring.IsValid())
        {
            upload.ring = MallocBytes(device, GRAPHICS_UPLOAD_RING_SIZE, MemoryUsage::HostUpload, "GraphicsUploadRing");
        }

        ReclaimStaging(upload);
        if (upload.ring.IsValid() && AllocateRing(upload.ring.count, upload.regions, bytes.size(), 16, offset))
        {
            upload.regions.push_back({ offset, offset + bytes.size(), ticket });
            std::memcpy(upload.ring.host + offset, bytes.data(), bytes.size());
            return upload.ring.handle;
        }

        const Array<u8> staging = MallocBytes(device, bytes.size(), MemoryUsage::HostUpload, "GraphicsUploadStaging");
        if (!staging.IsValid())
        {
            return {};
        }

        std::memcpy(staging.host, bytes.data(), bytes.size());
        GetResource(state, staging.handle).upload_ticket = ticket;
        upload.open->staging.push_back(staging.handle);
        offset = 0;
        return staging.handle;
    }

    u32 TakeUploadBatch(UploadState& upload)
    {
        const u64 completed = upload.timeline->GetValue();
        for (u32 index = 0; index < upload.batches.size(); ++index)
        {
            UploadBatch& batch = upload.batches[index];
            if (batch.ticket <= completed)
            {
                batch.allocator->Reset();
                batch.list->Begin();
                return index;
            }
        }

        UploadBatch batch;
        batch.allocator = RHI::GetRHI()->CreateCommandAllocator(upload.queue_type);
        batch.allocator->SetDebugName("GraphicsUploadAllocator");
        batch.list = RHI::GetRHI()->CreateCommandList(batch.allocator);
        batch.list->SetDebugName("GraphicsUploadList");
        batch.list->Begin();
        upload.batches.push_back(batch);
        return static_cast<u32>(upload.batches.size() - 1);
    }

    // Copies into what is still alive, then hands each image to the graphics queue for reading.
    void TranslateUpload(DeviceState& state, RHI::GPUCommandList& list, const Recording& record, u64 ticket)
    {
        UploadState& upload = state.upload;
        std::vector<Handle> images;

        for (const Command& command : record.commands)
        {
            Resource& dst = GetResource(state, command.second);
            if (dst.freed)
            {
                continue;
            }

            const Resource& src = GetResource(state, command.first);
            upload.acquires.push_back({ ticket, command.second });
            if (command.type == CommandType::CopyArray)
            {
                list.CopyBufferToBuffer(src.buffer, dst.buffer, command.size, command.first_offset, command.second_offset);
                dst.last_write = ResourceAccess::CopyDst;
                continue;
            }

            if (dst.state == ResourceAccess::Undefined)
            {
                state.texture_barriers.push_back(RHI::GPUTextureBarrier::MakeTextureBarrier(
                    dst.texture,
                    RHI::GPUTextureLayout::Undefined,
                    RHI::GPUTextureLayout::TransferDst));
                FlushBarriers(state, list);
                dst.state = ResourceAccess::CopyDst;
                images.push_back(command.second);
            }

            const u32 mip = command.args[0];
            list.CopyBufferToTexture(src.buffer, command.first_offset, dst.texture,
                GetMipSize(dst.image.width, mip), GetMipSize(dst.image.height, mip), mip, command.args[1]);
        }

        for (const Handle handle : images)
        {
            Resource& resource = GetResource(state, handle);
            state.texture_barriers.push_back(RHI::GPUTextureBarrier::MakeTextureBarrier(
                resource.texture,
                RHI::GPUTextureLayout::TransferDst,
                RHI::GPUTextureLayout::ShaderReadOnly,
                upload.queue_type,
                RHI::GPUQueueType::Graphics));
            resource.state = ResourceAccess::GraphicsRead | ResourceAccess::ComputeRead;
        }
        FlushBarriers(state, list);
    }

    // Gives the copy queue the closed batches in order, within the frame's budget, and always
    // through the ticket asked for.
    void SubmitQueuedUploads(DeviceState& state, u64 through, bool all)
    {
        UploadState& upload = state.upload;
        Device device;
        while (!upload.queued.empty())
        {
            QueuedUpload queued = upload.queued.front();
            const bool within = upload.frame_bytes == 0 || upload.frame_bytes + queued.bytes <= GRAPHICS_UPLOAD_BUDGET;
            if (!all && queued.ticket > through && !within)
            {
                return;
            }
            upload.queued.pop_front();

            UploadBatch& batch = upload.batches[TakeUploadBatch(upload)];
            batch.ticket = queued.ticket;
            TranslateUpload(state, *batch.list, *queued.recording, queued.ticket);
            batch.list->End();

            for (const Handle handle : queued.recording->staging)
            {
                Free(device, handle);
            }
            queued.recording->Reset();
            state.free_recordings.push_back(queued.recording);

            const RHI::GPUSemaphoreSubmit signal = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(upload.timeline, queued.ticket);
            const RHI::GPUSubmitInfo info = RHI::GPUSubmitInfo::MakeSubmitInfo(&batch.list, 1, nullptr, 0, &signal, 1);
            upload.queue->Submit(info);

            upload.submitted = queued.ticket;
            upload.frame_bytes += queued.bytes;
        }
    }

    // Has the graphics queue wait for the copy, and take over an image from the copy queue.
    void TakeOver(DeviceState& state, Resource& resource)
    {
        UploadState& upload = state.upload;
        resource.uploading = false;
        upload.wait = Math::Max(upload.wait, resource.upload_ticket);

        if (resource.kind == ResourceKind::Image && upload.queue_type != RHI::GPUQueueType::Graphics)
        {
            state.texture_barriers.push_back(RHI::GPUTextureBarrier::MakeTextureBarrier(
                resource.texture,
                RHI::GPUTextureLayout::TransferDst,
                RHI::GPUTextureLayout::ShaderReadOnly,
                upload.queue_type,
                RHI::GPUQueueType::Graphics));
        }
    }

    // A list that uses an upload before it is done submits the upload first and waits for it on
    // the GPU.
    void TakeOverUsed(DeviceState& state, RHI::GPUCommandList& list, const Recording& record)
    {
        UploadState& upload = state.upload;
        const auto take = [&](Handle handle)
        {
            Resource* resource = FindLiveResource(state, handle);
            if (resource == nullptr || !resource->uploading)
            {
                return;
            }

            if (upload.open != nullptr && resource->upload_ticket == upload.next_ticket)
            {
                CloseUploads(upload);
            }
            SubmitQueuedUploads(state, resource->upload_ticket, false);
            TakeOver(state, *resource);
            FlushBarriers(state, list);
        };

        for (const Command& command : record.commands)
        {
            take(command.first);
            take(command.second);
        }
        for (const Use& use : record.uses)
        {
            take(use.handle);
        }
        for (const ColorAttachment& color : record.colors)
        {
            take(color.image.handle);
        }
        for (const PassRecord& pass : record.passes)
        {
            if (pass.has_depth)
            {
                take(pass.depth.image.handle);
            }
        }
    }

    // Takes over what the finished uploads copied, so shaders that reach it without declaring it
    // see it, and wakes what waits for them.
    void AcquireUploads(DeviceState& state)
    {
        UploadState& upload = state.upload;
        const u64 completed = upload.timeline->GetValue();
        if (completed <= upload.acquired)
        {
            return;
        }

        while (!upload.acquires.empty() && upload.acquires.front().ticket <= completed)
        {
            Resource* resource = FindLiveResource(state, upload.acquires.front().handle);
            upload.acquires.pop_front();
            if (resource != nullptr && resource->uploading && !resource->freed)
            {
                TakeOver(state, *resource);
            }
        }

        if (!state.texture_barriers.empty())
        {
            RHI::GPUCommandList* list = BeginCommandList(state);
            FlushBarriers(state, *list);
            list->End();
            state.pending.push_back(list);
        }

        upload.acquired = completed;

        for (size_t index = 0; index < upload.waiters.size();)
        {
            if (upload.waiters[index].ticket > completed)
            {
                ++index;
                continue;
            }

            JobSystem::Get().Schedule(MakeResumeJob(std::coroutine_handle<>::from_address(upload.waiters[index].coroutine)), JobLane::Main);
            upload.waiters[index] = upload.waiters.back();
            upload.waiters.pop_back();
        }
    }

    // Resumes on the main lane once the graphics queue has taken over the upload.
    struct UploadDone
    {
        u64 ticket = 0;

        bool await_ready() const
        {
            return !g_state.initialized || ticket <= g_state.upload.acquired;
        }

        void await_suspend(std::coroutine_handle<> handle) const
        {
            g_state.upload.waiters.push_back({ ticket, handle.address() });
        }

        void await_resume() const
        {
        }
    };

    DeviceState& GetState()
    {
        ensure(g_state.initialized, "Graphics: the device is not initialized");
        return g_state;
    }
}

DECLARE_TABLE_STAT(GPUPasses, "Passes", GPU, PassColumns, FillPassTable);

namespace Graphics
{
    // Passes

    void ComputePass::Read(const Image& image)
    {
        Use(image.handle, ResourceAccess::ComputeRead);
    }

    void ComputePass::ReadWrite(Image& image)
    {
        Use(image.handle, ResourceAccess::ComputeReadWrite);
    }

    void ComputePass::SetShaderRaw(u32 shader, const void* parameters, u32 size)
    {
        AddShader(recording, shader, ShaderKind::Compute, parameters, size);
    }

    void ComputePass::DispatchRaw(u32 groups_x, u32 groups_y, u32 groups_z)
    {
        CheckShader(recording);

        Command command;
        command.type = CommandType::Dispatch;
        command.args[0] = groups_x;
        command.args[1] = groups_y;
        command.args[2] = groups_z;
        AddCommand(recording, command);
    }

    void ComputePass::DispatchIndirectRaw(const Array<DispatchIndirectCommand>& args, u64 first)
    {
        CheckShader(recording);
        Use(args.handle, ResourceAccess::IndirectRead);

        Command command;
        command.type = CommandType::DispatchIndirect;
        command.second = args.handle;
        command.second_offset = GetArrayOffset(args.handle, args.address) + first * sizeof(DispatchIndirectCommand);
        AddCommand(recording, command);
    }

    void ComputePass::Use(Handle handle, ResourceAccess access)
    {
        AddUse(recording, handle, access);
    }

    void RasterPass::Read(const Image& image)
    {
        Use(image.handle, ResourceAccess::GraphicsRead);
    }

    void RasterPass::SetShaderRaw(u32 shader, const void* parameters, u32 size)
    {
        AddShader(recording, shader, ShaderKind::Raster, parameters, size);
    }

    void RasterPass::SetViewport(float x, float y, float width, float height, float min_depth, float max_depth)
    {
        Command command;
        command.type = CommandType::SetViewport;
        command.args[0] = std::bit_cast<u32>(x);
        command.args[1] = std::bit_cast<u32>(y);
        command.args[2] = std::bit_cast<u32>(width);
        command.args[3] = std::bit_cast<u32>(height);
        command.args[4] = std::bit_cast<u32>(min_depth);
        command.args[5] = std::bit_cast<u32>(max_depth);
        AddCommand(recording, command);
    }

    void RasterPass::SetScissor(i32 x, i32 y, u32 width, u32 height)
    {
        Command command;
        command.type = CommandType::SetScissor;
        command.args[0] = static_cast<u32>(x);
        command.args[1] = static_cast<u32>(y);
        command.args[2] = width;
        command.args[3] = height;
        AddCommand(recording, command);
    }

    void RasterPass::DrawRaw(u32 vertex_count, u32 instance_count, u32 first_vertex, u32 first_instance)
    {
        CheckShader(recording);

        Command command;
        command.type = CommandType::Draw;
        command.args[0] = vertex_count;
        command.args[1] = instance_count;
        command.args[2] = first_vertex;
        command.args[3] = first_instance;
        AddCommand(recording, command);
    }

    void RasterPass::DrawIndexedRaw(const Array<u32>& indices, u32 index_count, u32 instance_count, u32 first_index,
                                    i32 vertex_offset, u32 first_instance)
    {
        CheckShader(recording);
        Use(indices.handle, ResourceAccess::IndexRead);

        Command command;
        command.type = CommandType::DrawIndexed;
        command.first = indices.handle;
        command.first_offset = GetArrayOffset(indices.handle, indices.address);
        command.args[0] = index_count;
        command.args[1] = instance_count;
        command.args[2] = first_index;
        command.args[3] = static_cast<u32>(vertex_offset);
        command.args[4] = first_instance;
        AddCommand(recording, command);
    }

    void RasterPass::DrawIndirectRaw(const Array<DrawIndirectCommand>& args, u32 draw_count, u64 first)
    {
        CheckShader(recording);
        Use(args.handle, ResourceAccess::IndirectRead);

        Command command;
        command.type = CommandType::DrawIndirect;
        command.second = args.handle;
        command.second_offset = GetArrayOffset(args.handle, args.address) + first * sizeof(DrawIndirectCommand);
        command.args[0] = draw_count;
        AddCommand(recording, command);
    }

    void RasterPass::DrawIndexedIndirectRaw(const Array<u32>& indices, const Array<DrawIndexedIndirectCommand>& args, u32 draw_count, u64 first)
    {
        CheckShader(recording);
        Use(indices.handle, ResourceAccess::IndexRead);
        Use(args.handle, ResourceAccess::IndirectRead);

        Command command;
        command.type = CommandType::DrawIndexedIndirect;
        command.first = indices.handle;
        command.first_offset = GetArrayOffset(indices.handle, indices.address);
        command.second = args.handle;
        command.second_offset = GetArrayOffset(args.handle, args.address) + first * sizeof(DrawIndexedIndirectCommand);
        command.args[0] = draw_count;
        AddCommand(recording, command);
    }

    void RasterPass::Use(Handle handle, ResourceAccess access)
    {
        AddUse(recording, handle, access);
    }

    // Command lists

    void CommandList::Copy(const Image& src, Image& dst)
    {
        CheckOutsidePass(recording);

        Command command;
        command.type = CommandType::CopyImage;
        command.first = src.handle;
        command.second = dst.handle;
        AddCommand(recording, command);
    }

    void CommandList::CopyArray(Handle src, u64 src_address, Handle dst, u64 dst_address, u64 size)
    {
        CheckOutsidePass(recording);

        Command command;
        command.type = CommandType::CopyArray;
        command.first = src;
        command.second = dst;
        command.first_offset = GetArrayOffset(src, src_address);
        command.second_offset = GetArrayOffset(dst, dst_address);
        command.size = size;
        AddCommand(recording, command);
    }

    void CommandList::CopyArrayToImage(Handle src, u64 src_address, const Image& dst, u32 mip, u32 layer)
    {
        CheckOutsidePass(recording);

        Command command;
        command.type = CommandType::CopyArrayToImage;
        command.first = src;
        command.second = dst.handle;
        command.first_offset = GetArrayOffset(src, src_address);
        command.args[0] = mip;
        command.args[1] = layer;
        AddCommand(recording, command);
    }

    void CommandList::CopyImageToArray(const Image& src, u32 mip, u32 layer, Handle dst, u64 dst_address)
    {
        CheckOutsidePass(recording);

        Command command;
        command.type = CommandType::CopyImageToArray;
        command.first = src.handle;
        command.second = dst;
        command.second_offset = GetArrayOffset(dst, dst_address);
        command.args[0] = mip;
        command.args[1] = layer;
        AddCommand(recording, command);
    }

    void CommandList::FillArray(Handle dst, u64 address, u64 size, u32 value)
    {
        CheckOutsidePass(recording);
        const u64 offset = GetArrayOffset(dst, address);
        ensure(offset % 4 == 0 && size % 4 == 0, "Graphics: Fill covers whole words");

        Command command;
        command.type = CommandType::FillArray;
        command.first = dst;
        command.first_offset = offset;
        command.size = size;
        command.args[0] = value;
        AddCommand(recording, command);
    }

    ComputePass CommandList::BeginComputePass(std::string_view name)
    {
        BeginPass(GetRecording(recording), name, CommandType::BeginComputePass);

        ComputePass pass;
        pass.recording = recording;
        return pass;
    }

    RasterPass CommandList::BeginRasterPass(std::string_view name, const RasterPassDesc& desc)
    {
        ensure(desc.color_attachments.size() <= MaxColorAttachments, "Graphics: at most %u color attachments", MaxColorAttachments);
        ensure(!desc.color_attachments.empty() || desc.depth_attachment != nullptr, "Graphics: a raster pass needs an attachment");

        Recording& record = GetRecording(recording);
        const u32 index = BeginPass(record, name, CommandType::BeginRasterPass);

        PassRecord& pass = record.passes[index];
        pass.first_color = static_cast<u32>(record.colors.size());
        pass.color_count = static_cast<u32>(desc.color_attachments.size());
        pass.has_depth = desc.depth_attachment != nullptr;
        pass.render_width = desc.render_width;
        pass.render_height = desc.render_height;
        if (pass.has_depth)
        {
            pass.depth = *desc.depth_attachment;
        }
        record.colors.insert(record.colors.end(), desc.color_attachments.begin(), desc.color_attachments.end());

        RasterPass raster;
        raster.recording = recording;
        return raster;
    }

    void CommandList::EndPass()
    {
        Recording& record = GetRecording(recording);
        ensure(record.open_pass != InvalidResourceIndex, "Graphics: no pass to end");

        PassRecord& pass = record.passes[record.open_pass];
        pass.use_count = static_cast<u32>(record.uses.size()) - pass.first_use;
        record.open_pass = InvalidResourceIndex;

        Command command;
        command.type = CommandType::EndPass;
        record.commands.push_back(command);
    }

    // Uploads

    void Upload(Device&, Image& image, std::span<const u8> texels, u32 mip, u32 layer)
    {
        DeviceState& state = GetState();
        Resource& resource = GetResource(state, image.handle);
        ensure(resource.kind == ResourceKind::Image && resource.state == ResourceAccess::Undefined
            && (!resource.uploading || (state.upload.open != nullptr && resource.upload_ticket == state.upload.next_ticket)),
            "Graphics: uploads go to images nothing has used, within one frame");
        ensure(mip < resource.image.mips && layer < resource.image.layers, "Graphics: no mip %u or layer %u to upload", mip, layer);
        if (texels.empty())
        {
            return;
        }

        const u64 ticket = OpenUploads(state, resource);
        u64 offset = 0;
        const Handle staging = StageUpload(state, texels, ticket, offset);
        if (staging.index == InvalidResourceIndex)
        {
            return;
        }

        Command command;
        command.type = CommandType::CopyArrayToImage;
        command.first = staging;
        command.second = image.handle;
        command.first_offset = offset;
        command.args[0] = mip;
        command.args[1] = layer;
        state.upload.open->commands.push_back(command);
        state.upload.open_bytes += texels.size();

        resource.upload_ticket = ticket;
        resource.uploading = true;
    }

    void UploadBytes(Device&, Handle array, std::span<const u8> bytes, u64 offset)
    {
        DeviceState& state = GetState();
        Resource& resource = GetResource(state, array);
        ensure(resource.kind == ResourceKind::Array && !resource.frame && resource.last_write == ResourceAccess::Undefined && resource.readers == ResourceAccess::Undefined
            && (!resource.uploading || (state.upload.open != nullptr && resource.upload_ticket == state.upload.next_ticket)),
            "Graphics: uploads go to arrays nothing has used, within one frame");
        if (bytes.empty())
        {
            return;
        }

        const u64 ticket = OpenUploads(state, resource);
        u64 staging_offset = 0;
        const Handle staging = StageUpload(state, bytes, ticket, staging_offset);
        if (staging.index == InvalidResourceIndex)
        {
            return;
        }

        Command command;
        command.type = CommandType::CopyArray;
        command.first = staging;
        command.second = array;
        command.first_offset = staging_offset;
        command.second_offset = offset;
        command.size = bytes.size();
        state.upload.open->commands.push_back(command);
        state.upload.open_bytes += bytes.size();

        resource.upload_ticket = ticket;
        resource.uploading = true;
    }

    // Device

    CommandList Device::CreateCommandList()
    {
        CommandList list;
        list.recording = TakeRecording(GetState());
        return list;
    }

    void Device::Submit(std::span<CommandList> command_lists)
    {
        SCOPE_CYCLE_COUNTER(Submit);

        DeviceState& device = GetState();
        RequestShaderAssets();
        AcquireUploads(device);

        RHI::GPUCommandList* list = nullptr;
        for (CommandList& command_list : command_lists)
        {
            Recording& record = GetRecording(command_list.recording);
            if (!record.commands.empty())
            {
                if (list == nullptr)
                {
                    list = BeginCommandList(device);
                }
                TakeOverUsed(device, *list, record);
                Translate(device, *list, record);
            }

            record.Reset();
            device.free_recordings.push_back(command_list.recording);
            command_list.recording = nullptr;
        }

        if (list != nullptr)
        {
            list->End();
            device.pending.push_back(list);
        }
    }

    void Device::Present()
    {
        SCOPE_CYCLE_COUNTER(Present);

        DeviceState& device = GetState();
        AcquireUploads(device);
        RecordStats(device);

        const bool presenting = device.acquired;
        const bool acquire_submitted = device.acquire_submitted;

        FrameSlot& slot = device.frames[device.frame_slot];
        if (presenting || slot.timing)
        {
            RHI::GPUCommandList* list = BeginCommandList(device);
            if (presenting)
            {
                Transition(device, { BackbufferIndex, device.resources[BackbufferIndex].generation }, ResourceAccess::Present);
                FlushBarriers(device, *list);
            }
            if (slot.timing)
            {
                list->WriteTimestamp(slot.queries, 1);
            }
            list->End();
            device.pending.push_back(list);
        }

        Flush(device);

        if (presenting)
        {
            // An earlier flush already signaled the present semaphore, so the last commands are
            // waited for here instead.
            if (acquire_submitted)
            {
                device.timeline->Wait(device.signaled_value);
            }

            if (!device.queue->Present(device.swapchain))
            {
                device.resize_pending = true;
            }

            device.acquired = false;
            device.acquire_submitted = false;
        }

        EndFrame(device);

        slot.value = device.signaled_value;
        device.frame_slot = (device.frame_slot + 1) % FramesInFlight;

        FrameSlot& next = device.frames[device.frame_slot];
        {
            SCOPE_CYCLE_COUNTER(FrameWait);
            device.timeline->Wait(next.value);
        }
        ReadTimings(device, next);
        ResetFrameSlot(next);

        CloseUploads(device.upload);
        device.upload.frame_bytes = 0;
        SubmitQueuedUploads(device, 0, false);
    }

    void Device::WaitIdle()
    {
        DeviceState& device = GetState();

        CloseUploads(device.upload);
        SubmitQueuedUploads(device, 0, true);
        device.upload.timeline->Wait(device.upload.submitted);
        AcquireUploads(device);

        Flush(device);
        device.timeline->Wait(device.signaled_value);

        for (FrameSlot& slot : device.frames)
        {
            ResetFrameSlot(slot);
        }

        GarbageCollect();
    }

    void Device::GarbageCollect()
    {
        DeviceState& device = GetState();
        const u64 completed = device.timeline->GetValue();
        const u64 uploaded = device.upload.timeline->GetValue();
        ReclaimStaging(device.upload);

        for (auto iterator = device.releases.begin(); iterator != device.releases.end();)
        {
            if (iterator->value > completed || iterator->upload_value > uploaded)
            {
                ++iterator;
                continue;
            }

            ReleaseResource(device, iterator->index);
            iterator = device.releases.erase(iterator);
        }
    }

    Image Device::Backbuffer()
    {
        DeviceState& device = GetState();
        ApplyPendingResize(device);

        const Resource& backbuffer = device.resources[BackbufferIndex];
        Image image = backbuffer.image;
        image.handle = { BackbufferIndex, backbuffer.generation };
        return image;
    }

    // Allocation

    Array<u8> MallocBytes(Device&, u64 size, MemoryUsage usage, const char* name)
    {
        DeviceState& state = GetState();
        if (size == 0)
        {
            return {};
        }
        if (usage == MemoryUsage::Frame)
        {
            return MallocFrame(state, size);
        }

        RHI::GPUBufferDesc desc = {};
        desc.size = size;
        desc.heap_type = GetHeap(usage);
        desc.flags = RHI::GPUBufferFlag::Storage | RHI::GPUBufferFlag::Index | RHI::GPUBufferFlag::Indirect;

        RHI::GPUBuffer* buffer = RHI::GetRHI()->CreateBuffer(desc);
        if (buffer == nullptr)
        {
            Log::Error("[Graphics] Could not allocate %llu bytes for %s\n", static_cast<unsigned long long>(size), name != nullptr ? name : "an array");
            return {};
        }

        if (name != nullptr)
        {
            buffer->SetDebugName(name);
        }

        void* host = usage != MemoryUsage::DeviceLocal ? buffer->Lock() : nullptr;

        const Handle handle = AllocateResource(state, ResourceKind::Array);
        Resource& resource = state.resources[handle.index];
        resource.buffer = buffer;
        resource.mapped = host != nullptr;

        return { handle, buffer->GetVirtualAddress(), size, static_cast<u8*>(host) };
    }

    Image Malloc(Device&, const ImageDesc& desc)
    {
        DeviceState& state = GetState();
        if (desc.width == 0 || desc.height == 0 || desc.format == RHI::GPUFormat::Unknown)
        {
            return {};
        }

        RHI::GPUTextureDesc texture_desc = {};
        texture_desc.format = desc.format;
        texture_desc.dimension = RHI::GPUTextureDimension::Texture2D;
        texture_desc.width = desc.width;
        texture_desc.height = desc.height;
        texture_desc.mip_level_count = Math::Max(1u, desc.mips);
        texture_desc.layer_count = Math::Max(1u, desc.layers);
        texture_desc.flags = RHI::GPUTextureFlag::TransferSrc | RHI::GPUTextureFlag::TransferDst;
        if (HasUsage(desc.usage, ImageUsage::Sampled))
        {
            texture_desc.flags |= RHI::GPUTextureFlag::SRV;
        }
        if (HasUsage(desc.usage, ImageUsage::Storage))
        {
            texture_desc.flags |= RHI::GPUTextureFlag::UAV;
        }
        if (HasUsage(desc.usage, ImageUsage::ColorTarget))
        {
            texture_desc.flags |= RHI::GPUTextureFlag::RenderTarget;
        }
        if (HasUsage(desc.usage, ImageUsage::DepthTarget))
        {
            texture_desc.flags |= RHI::GPUTextureFlag::DepthTarget;
        }

        RHI::GPUTexture* texture = RHI::GetRHI()->CreateTexture(texture_desc);
        if (texture == nullptr)
        {
            Log::Error("[Graphics] Could not allocate the image %s\n", desc.name != nullptr ? desc.name : "");
            return {};
        }

        if (desc.name != nullptr)
        {
            texture->SetDebugName(desc.name);
        }

        Image image;
        image.width = desc.width;
        image.height = desc.height;
        image.mips = texture_desc.mip_level_count;
        image.layers = texture_desc.layer_count;
        image.format = desc.format;

        if (HasUsage(desc.usage, ImageUsage::Sampled))
        {
            image.texture_index = state.textures.Allocate(1);
            ensure(image.texture_index != InvalidResourceIndex, "Graphics: out of texture indices");
            RHI::GetRHI()->SetTexture(image.texture_index, texture);
        }

        if (HasUsage(desc.usage, ImageUsage::Storage))
        {
            image.storage_index = state.storage.Allocate(image.mips);
            ensure(image.storage_index != InvalidResourceIndex, "Graphics: out of storage texture indices");
            for (u32 mip = 0; mip < image.mips; ++mip)
            {
                RHI::GetRHI()->SetRWTexture(image.storage_index + mip, texture, mip);
            }
        }

        image.handle = AllocateResource(state, ResourceKind::Image);
        Resource& resource = state.resources[image.handle.index];
        resource.texture = texture;
        resource.image = image;
        return image;
    }

    void Free(Device&, Handle handle)
    {
        if (handle.index == InvalidResourceIndex || !g_state.initialized)
        {
            return;
        }

        DeviceState& state = g_state;
        if (handle.index < state.resources.size() && state.resources[handle.index].frame)
        {
            return;
        }

        Resource& resource = GetResource(state, handle);
        ensure(resource.kind != ResourceKind::Backbuffer, "Graphics: the back buffer is not freed");
        ensure(!resource.freed, "Graphics: freed twice");

        resource.freed = true;
        state.releases.push_back({ handle.index, state.signaled_value + (state.pending.empty() ? 0u : 1u), resource.upload_ticket });
    }

    void Free(Device& device, Image& image)
    {
        Free(device, image.handle);
        image = {};
    }

    u32 RegisterShader(const ShaderDesc& desc)
    {
        std::vector<ShaderEntry>& shaders = GetShaders();
        ShaderEntry entry;
        entry.desc = desc;
        if (entry.desc.name == nullptr)
        {
            entry.desc.name = "Shader";
        }
        shaders.push_back(entry);
        return static_cast<u32>(shaders.size() - 1);
    }

    void SetShaderCode(u32 shader, ShaderStage stage, std::span<const u8> code)
    {
        ensure(shader < GetShaders().size() && stage <= ShaderStage::Compute, "Graphics: no shader %u to give code", shader);

        ShaderEntry& entry = GetShaders()[shader];
        entry.code[static_cast<u32>(stage)] = code;
        DropPipelines(entry);
    }

    // Called by GraphicsModule

    void InitializeGraphics()
    {
        DeviceState& state = g_state;
        RHI::IRHI* rhi = RHI::GetRHI();
        ensure(rhi != nullptr, "Graphics: the RHI is not initialized");

        const RHI::GPUAdapter adapter = rhi->GetAdapter();

        state.queue = rhi->GetQueue(RHI::GPUQueueType::Graphics);
        state.timeline = rhi->CreateSemaphore(0);
        state.timeline->SetDebugName("GraphicsTimeline");
        state.signaled_value = 0;

        UploadState& upload = state.upload;
        upload.queue_type = CVarCopyQueue.Get() && adapter.transfer_queue ? RHI::GPUQueueType::Transfer : RHI::GPUQueueType::Graphics;
        upload.queue = rhi->GetQueue(upload.queue_type);
        upload.timeline = rhi->CreateSemaphore(0);
        upload.timeline->SetDebugName("GraphicsUploadTimeline");

        const Handle backbuffer = AllocateResource(state, ResourceKind::Backbuffer);
        ensure(backbuffer.index == BackbufferIndex);

        state.textures.used.assign(Math::Min(adapter.max_sampled_textures, Math::Min(RHI::TEXTURE_COUNT, GRAPHICS_TEXTURE_SLOT_COUNT)), false);
        state.storage.used.assign(Math::Min(adapter.max_storage_textures, Math::Min(RHI::RW_TEXTURE_COUNT, GRAPHICS_STORAGE_TEXTURE_SLOT_COUNT)), false);
        CreateSamplers(state);

        state.timestamp_period = adapter.timestamp_period;
        state.timestamp_mask = adapter.timestamp_valid_bits >= 64 ? ~0ull : (1ull << adapter.timestamp_valid_bits) - 1;
        const bool timestamps = adapter.timestamp_query_support && adapter.timestamp_valid_bits > 0;

        for (FrameSlot& slot : state.frames)
        {
            slot.allocator = rhi->CreateCommandAllocator(RHI::GPUQueueType::Graphics);
            slot.allocator->SetDebugName("GraphicsCommandAllocator");

            if (timestamps)
            {
                slot.queries = rhi->CreateQueryPool(QueryCapacity);
                slot.queries->SetDebugName("GraphicsPassQueries");
            }
        }

        CreateSwapchain(state);
        state.initialized = true;
        ++g_device_epoch;
    }

    void ShutdownGraphics()
    {
        if (!g_state.initialized)
        {
            return;
        }

        DeviceState& state = g_state;
        Device device;

        for (auto& entry : state.bitmaps)
        {
            Free(device, entry.second);
        }
        state.bitmaps.clear();
        ReleaseShaders();

        // The uploads copy from the ring, so they go before it is freed.
        CloseUploads(state.upload);
        SubmitQueuedUploads(state, 0, true);
        Free(device, state.upload.ring);

        EndFrame(state);
        if (state.frame.ring.IsValid())
        {
            GetResource(state, state.frame.ring.handle).frame = false;
            Free(device, state.frame.ring);
        }

        device.WaitIdle();

        u32 leaks = 0;
        for (u32 index = 0; index < state.resources.size(); ++index)
        {
            const ResourceKind kind = state.resources[index].kind;
            if (kind != ResourceKind::Free && kind != ResourceKind::Backbuffer)
            {
                ReleaseResource(state, index);
                ++leaks;
            }
        }

        if (leaks > 0)
        {
            Log::Warning("[Graphics] %u objects were not freed before shutdown\n", leaks);
        }

        if (state.window != nullptr)
        {
            state.window->on_window_resize_multicast.Remove(state.resize_handle);
            state.window->on_vsync_changed_multicast.Remove(state.vsync_handle);
        }
        delete state.swapchain;

        for (FrameSlot& slot : state.frames)
        {
            for (RHI::GPUCommandList* list : slot.lists)
            {
                delete list;
            }
            delete slot.allocator;
            delete slot.queries;
        }

        for (RHI::GPUSampler* sampler : state.samplers)
        {
            delete sampler;
        }

        for (UploadBatch& batch : state.upload.batches)
        {
            delete batch.list;
            delete batch.allocator;
        }

        delete state.upload.timeline;
        delete state.timeline;

        state = DeviceState();
    }

    void FlushUploads()
    {
        DeviceState& state = g_state;
        if (!state.initialized || state.upload.waiters.empty())
        {
            return;
        }

        CloseUploads(state.upload);
        SubmitQueuedUploads(state, 0, true);
        AcquireUploads(state);
    }

    void RequestBackbufferExtent(u32 width, u32 height)
    {
        const Vector2i extent(static_cast<i32>(width), static_cast<i32>(height));
        if (!g_state.initialized)
        {
            g_headless_extent = extent;
            return;
        }

        g_state.requested_extent = extent;
        g_state.resize_pending = true;
    }
}

// The bitmap is loaded once its image can be sampled; until then, a reload keeps drawing the
// image before it.
Task<bool> Bitmap::OnLoaded(u64 id, Bitmap& bitmap, const BulkReader& bulk)
{
    const u64 generation = ++g_bitmap_generations[id];

    std::vector<u8> texels(bitmap.texels.size);
    co_await bulk.Read(bitmap.texels, texels.data());

    Device device;
    if (!g_state.initialized || g_bitmap_generations[id] != generation || texels.empty())
    {
        co_return false;
    }

    Image image = Malloc(device, MakeImageDesc(bitmap, bulk.path.c_str()));
    if (!image.IsValid())
    {
        co_return false;
    }

    for (u32 mip = 0; mip < image.mips; ++mip)
    {
        const std::span<const u8> mip_texels(texels.data() + GetBitmapMipOffset(bitmap, mip), GetBitmapMipSize(bitmap, mip));
        Upload(device, image, mip_texels, mip);
    }

    const u32 epoch = g_device_epoch;
    co_await UploadDone{ GetResource(g_state, image.handle).upload_ticket };

    // A device that stopped took the image with it.
    if (!g_state.initialized || g_device_epoch != epoch)
    {
        co_return false;
    }
    if (g_bitmap_generations[id] != generation)
    {
        Free(device, image);
        co_return false;
    }

    if (HasBitmapFlags(bitmap.flags, BitmapFlags::CpuReadable))
    {
        bitmap.cpu_texels = std::move(texels);
    }

    Image& slot = g_state.bitmaps[id];
    Free(device, slot);
    slot = image;
    bitmap.image = image;

    Log::Printf("[Asset] Loaded %s on the GPU\n", bulk.path.c_str());
    co_return true;
}

void Bitmap::OnUnloaded(u64 id)
{
    ++g_bitmap_generations[id];

    const auto iterator = g_state.bitmaps.find(id);
    if (iterator != g_state.bitmaps.end())
    {
        Device device;
        Free(device, iterator->second);
        g_state.bitmaps.erase(iterator);
    }
}

std::optional<Graphics::Sprite> Graphics::FindSprite(u64 sheet, std::string_view name)
{
    AssetManager& assets = AssetManager::Get();
    const AssetRef<SpriteSheet> found = assets.Get<SpriteSheet>({ sheet });

    if (!found.IsValid())
    {
        return std::nullopt;
    }

    const AssetRef<::Bitmap> atlas = assets.Get<::Bitmap>({ found->atlas });
    return atlas.IsValid() ? FindSprite(*found, name, *atlas) : std::nullopt;
}
