#include "Graphics.h"

#include <algorithm>
#include <array>
#include <Assertion.h>
#include <cmath>
#include <cstring>
#include <deque>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <Application.h>
#include <Common/RHI.h>
#include <Jobs/JobResume.h>
#include <Jobs/JobSystem.h>
#include <Jobs/Task.h>
#include <Log.h>
#include <Math/MathUtils.h>
#include <Module.h>
#include <Stats.h>
#include <Utils/Thread.h>
#include <Window.h>

#include "FrameQueues.h"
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
        OSWindow* window = nullptr;
        DelegateHandle resize_handle;
        DelegateHandle vsync_handle;

        RHI::GPUSwapchain* swapchain = nullptr;
        RHI::GPUCommandList* command_list = nullptr;
        RenderGraph* graph = nullptr;

        // The back buffers no longer match the surface: the window was resized, or
        // the swapchain reported that it is out of date.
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

    // A copy a frame requested, in a read-back buffer of its slot.
    struct ReadbackCopy
    {
        std::unique_ptr<RHI::GPUBuffer> buffer;
        u64 buffer_size = 0;

        RHI::GPUTextureCopyFootprint footprint;
        TextureReadback readback;

        // The image of a stat the copy is made into a thumbnail for, or none for the copy
        // that GetLatestReadback gives.
        StatImageArray* stat = nullptr;
        u32 image = 0;

        bool pending = false;
    };

    struct ReadbackSlot
    {
        // Kept with their buffers from frame to frame, and only added to.
        std::vector<ReadbackCopy> copies;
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

    // Whether the frame copies a texture for GetLatestReadback already, which it does once.
    bool IsReadingBackLatest()
    {
        for (const ReadbackCopy& copy : s_readback.slots[RHI::GetCurrentFrame()].copies)
        {
            if (copy.pending && copy.stat == nullptr)
            {
                return true;
            }
        }

        return false;
    }

    // The longest side of a thumbnail, in pixels.
    constexpr u32 ThumbnailSize = 320;

    // A thumbnail made from a read-back, in RGBA8 with its rows tightly packed, which the
    // frame copies into its texture from the staging buffer of its slot.
    struct ThumbnailUpload
    {
        u64 key = 0;
        StatImageArray* stat = nullptr;
        u32 image = 0;

        u32 width = 0;
        u32 height = 0;
        std::vector<u8> pixels;

        RHI::GPUTextureCopyFootprint footprint;
        u64 offset = 0;
    };

    struct ThumbnailState
    {
        // The thumbnails made as the frame began. Their pixels are kept from frame to frame,
        // past the count, to be written again.
        std::vector<ThumbnailUpload> uploads;
        u32 upload_count = 0;

        // The texels a thumbnail samples, before its view turns them into pixels.
        std::vector<std::array<float, 4>> texels;

        // One per frame in flight, as the GPU has finished the copies of a frame when its
        // slot comes round again.
        std::array<std::unique_ptr<RHI::GPUBuffer>, RHI::CONCURRENT_FRAME_COUNT> staging;
        std::array<u64, RHI::CONCURRENT_FRAME_COUNT> staging_size = {};

        // The size of each thumbnail texture in FindTexture, under its key.
        std::unordered_map<u64, std::pair<u32, u32>> textures;

        // The images already reported as not to be read back, so the log has them once.
        std::unordered_set<u64> reported;
    };

    ThumbnailState s_thumbnails;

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

    RHI::GPUTextureDesc GetThumbnailDesc(u32 width, u32 height)
    {
        return RHI::GPUTextureDesc::Texture2D(
            RHI::GPUFormat::RGBA8_UNORM,
            width,
            height,
            RHI::GPUTextureFlag::TransferDst | RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::SRGBView);
    }

    // The formats ReadTexel decodes.
    bool CanMakeThumbnail(RHI::GPUFormat format)
    {
        switch (format)
        {
            case RHI::GPUFormat::RGBA8_UNORM:
            case RHI::GPUFormat::RGBA8_SRGB:
            case RHI::GPUFormat::BGRA8_UNORM:
            case RHI::GPUFormat::BGRA8_SRGB:
            case RHI::GPUFormat::R16_FLOAT:
            case RHI::GPUFormat::RG16_FLOAT:
            case RHI::GPUFormat::RGBA16_FLOAT:
            case RHI::GPUFormat::R11G11B10_FLOAT:
            case RHI::GPUFormat::R32_FLOAT:
            case RHI::GPUFormat::RG32_FLOAT:
            case RHI::GPUFormat::RGB32_FLOAT:
            case RHI::GPUFormat::RGBA32_FLOAT:
                return true;
            default:
                return false;
        }
    }

    float HalfToFloat(u16 half)
    {
        const u32 exponent = (half >> 10) & 0x1f;
        const u32 mantissa = half & 0x3ff;

        float value = 0.0f;

        if (exponent == 0)
        {
            value = std::ldexp(static_cast<float>(mantissa), -24);
        }
        else if (exponent == 31)
        {
            value = mantissa == 0 ? INFINITY : NAN;
        }
        else
        {
            value = std::ldexp(static_cast<float>(mantissa | 0x400), static_cast<int>(exponent) - 25);
        }

        return (half & 0x8000) != 0 ? -value : value;
    }

    // An unsigned float of a packed format, with a 5 bit exponent.
    float PackedFloatToFloat(u32 bits, u32 mantissa_bits)
    {
        const u32 exponent = bits >> mantissa_bits;
        const u32 mantissa = bits & ((1u << mantissa_bits) - 1);
        const int shift = static_cast<int>(mantissa_bits);

        if (exponent == 0)
        {
            return std::ldexp(static_cast<float>(mantissa), -14 - shift);
        }

        if (exponent == 31)
        {
            return mantissa == 0 ? INFINITY : NAN;
        }

        return std::ldexp(static_cast<float>(mantissa | (1u << mantissa_bits)), static_cast<int>(exponent) - 15 - shift);
    }

    float SRGBToLinear(float value)
    {
        return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
    }

    float LinearToSRGB(float value)
    {
        return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
    }

    // Clamps to 0 to 1, which also takes NaN to 0.
    u8 ToUnorm8(float value)
    {
        const float clamped = value > 0.0f ? Math::Min(value, 1.0f) : 0.0f;

        return static_cast<u8>(clamped * 255.0f + 0.5f);
    }

    // A texel as a shader samples it, with an sRGB format decoded to linear. A channel the
    // format lacks is 0, and alpha 1.
    std::array<float, 4> ReadTexel(const u8* texel, RHI::GPUFormat format)
    {
        std::array<float, 4> value = { 0.0f, 0.0f, 0.0f, 1.0f };

        switch (format)
        {
            case RHI::GPUFormat::RGBA8_UNORM:
            case RHI::GPUFormat::RGBA8_SRGB:
            case RHI::GPUFormat::BGRA8_UNORM:
            case RHI::GPUFormat::BGRA8_SRGB:
            {
                for (u32 channel = 0; channel < 4; ++channel)
                {
                    value[channel] = texel[channel] / 255.0f;
                }

                if (format == RHI::GPUFormat::BGRA8_UNORM || format == RHI::GPUFormat::BGRA8_SRGB)
                {
                    std::swap(value[0], value[2]);
                }

                if (format == RHI::GPUFormat::RGBA8_SRGB || format == RHI::GPUFormat::BGRA8_SRGB)
                {
                    for (u32 channel = 0; channel < 3; ++channel)
                    {
                        value[channel] = SRGBToLinear(value[channel]);
                    }
                }

                break;
            }
            case RHI::GPUFormat::R16_FLOAT:
            case RHI::GPUFormat::RG16_FLOAT:
            case RHI::GPUFormat::RGBA16_FLOAT:
            {
                const u32 channels = format == RHI::GPUFormat::R16_FLOAT ? 1 : format == RHI::GPUFormat::RG16_FLOAT ? 2 : 4;

                for (u32 channel = 0; channel < channels; ++channel)
                {
                    u16 half = 0;
                    std::memcpy(&half, texel + channel * sizeof(u16), sizeof(u16));

                    value[channel] = HalfToFloat(half);
                }

                break;
            }
            case RHI::GPUFormat::R11G11B10_FLOAT:
            {
                u32 packed = 0;
                std::memcpy(&packed, texel, sizeof(u32));

                value[0] = PackedFloatToFloat(packed & 0x7ff, 6);
                value[1] = PackedFloatToFloat((packed >> 11) & 0x7ff, 6);
                value[2] = PackedFloatToFloat(packed >> 22, 5);

                break;
            }
            case RHI::GPUFormat::R32_FLOAT:
            case RHI::GPUFormat::RG32_FLOAT:
            case RHI::GPUFormat::RGB32_FLOAT:
            case RHI::GPUFormat::RGBA32_FLOAT:
            {
                const u32 channels = RHI::GetFormatBytesPerPixel(format) / sizeof(float);

                std::memcpy(value.data(), texel, channels * sizeof(float));

                break;
            }
            default:
                break;
        }

        return value;
    }

    // Makes the thumbnail of the copy of a stat image. Each pixel averages four texels of the
    // box it covers, which is cheaper than all of them and still smooths the edges.
    void MakeThumbnail(const ReadbackCopy& copy, const u8* source)
    {
        const TextureReadback& readback = copy.readback;
        const StatImageView view = copy.stat->GetImages()[copy.image].view;
        const auto [width, height] = GetThumbnailSize(readback.width, readback.height);
        const u32 texel_size = RHI::GetFormatBytesPerPixel(readback.format);

        if (s_thumbnails.upload_count == s_thumbnails.uploads.size())
        {
            s_thumbnails.uploads.emplace_back();
        }

        ThumbnailUpload& upload = s_thumbnails.uploads[s_thumbnails.upload_count++];
        upload.key = GetThumbnailKey(*copy.stat, copy.image);
        upload.stat = copy.stat;
        upload.image = copy.image;
        upload.width = width;
        upload.height = height;
        upload.pixels.resize(static_cast<size_t>(width) * height * 4);

        std::vector<std::array<float, 4>>& texels = s_thumbnails.texels;
        texels.resize(static_cast<size_t>(width) * height);

        for (u32 y = 0; y < height; ++y)
        {
            for (u32 x = 0; x < width; ++x)
            {
                std::array<float, 4> sum = {};

                for (u32 sample = 0; sample < 4; ++sample)
                {
                    const float sample_x = (static_cast<float>(x) + 0.25f + 0.5f * static_cast<float>(sample & 1)) * readback.width / width;
                    const float sample_y = (static_cast<float>(y) + 0.25f + 0.5f * static_cast<float>(sample >> 1)) * readback.height / height;
                    const u32 texel_x = Math::Min(static_cast<u32>(sample_x), readback.width - 1);
                    const u32 texel_y = Math::Min(static_cast<u32>(sample_y), readback.height - 1);

                    const std::array<float, 4> texel = ReadTexel(source + texel_y * copy.footprint.row_pitch + texel_x * texel_size, readback.format);

                    for (u32 channel = 0; channel < 4; ++channel)
                    {
                        sum[channel] += texel[channel] * 0.25f;
                    }
                }

                texels[static_cast<size_t>(y) * width + x] = sum;
            }
        }

        // The range of red that Depth stretches, over the finite values.
        float least = INFINITY;
        float most = -INFINITY;

        if (view == StatImageView::Depth)
        {
            for (const std::array<float, 4>& texel : texels)
            {
                if (std::isfinite(texel[0]))
                {
                    least = Math::Min(least, texel[0]);
                    most = Math::Max(most, texel[0]);
                }
            }
        }

        const float range = most > least ? most - least : 1.0f;

        for (size_t index = 0; index < texels.size(); ++index)
        {
            const std::array<float, 4>& texel = texels[index];
            u8* pixel = upload.pixels.data() + index * 4;

            switch (view)
            {
                case StatImageView::Color:
                    for (u32 channel = 0; channel < 3; ++channel)
                    {
                        pixel[channel] = ToUnorm8(LinearToSRGB(Math::Max(texel[channel], 0.0f)));
                    }
                    break;
                case StatImageView::Signed:
                    for (u32 channel = 0; channel < 3; ++channel)
                    {
                        pixel[channel] = ToUnorm8(texel[channel] * 0.5f + 0.5f);
                    }
                    break;
                case StatImageView::Depth:
                    pixel[0] = pixel[1] = pixel[2] = ToUnorm8((texel[0] - least) / range);
                    break;
                case StatImageView::Red:
                    pixel[0] = pixel[1] = pixel[2] = ToUnorm8(texel[0]);
                    break;
            }

            pixel[3] = 255;
        }
    }

    // Takes the copies out of the current frame slot, whose GPU work has finished. The copy
    // GetLatestReadback gives is packed tightly, and the copy of a stat image is made into its
    // thumbnail.
    void RetireReadback()
    {
        s_thumbnails.upload_count = 0;

        for (ReadbackCopy& copy : s_readback.slots[RHI::GetCurrentFrame()].copies)
        {
            if (!copy.pending)
            {
                continue;
            }

            const u8* source = static_cast<const u8*>(copy.buffer->Lock());

            if (copy.stat != nullptr)
            {
                MakeThumbnail(copy, source);
            }
            else
            {
                const RHI::GPUTextureCopyFootprint& footprint = copy.footprint;
                s_readback.pixels.resize(footprint.row_size * footprint.row_count);

                for (u32 row = 0; row < footprint.row_count; ++row)
                {
                    std::memcpy(
                        s_readback.pixels.data() + row * footprint.row_size,
                        source + row * footprint.row_pitch,
                        footprint.row_size);
                }

                s_readback.latest = copy.readback;
                s_readback.latest.pixels = s_readback.pixels;
                s_readback.has_latest = true;
            }

            copy.buffer->Unlock();
            copy.pending = false;
        }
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

    PipelineCache s_pipeline_cache;

    std::unordered_map<u64, std::unique_ptr<RHI::GPUShader>> s_shaders;

    std::unordered_map<u64, Texture2D> s_textures;
    std::unordered_map<u64, Model> s_models;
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
        // The bottom level structure of each model under its key, and the keys of the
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

    // The builder of the geometry of the model in the geometry pools, one for each
    // submesh. It holds the addresses of the pools, so it is made when it is used.
    std::unique_ptr<RHI::GPUAccelerationStructureBuilder> CreateBottomLevelBuilder(const Model& model)
    {
        std::unique_ptr<RHI::GPUAccelerationStructureBuilder> builder(RHI::GetRHI()->CreateAccelerationStructureBuilder(RHI::GPUAccelerationStructureType::BottomLevel));

        for (const Submesh& submesh : model.submeshes)
        {
            RHI::GPUAccelerationStructureTriangles triangles;
            triangles.vertex_buffer = s_vertex_pool.GetBuffer();
            triangles.vertex_offset = model.vertices.offset * sizeof(Vertex);
            triangles.vertex_format = RHI::GPUFormat::RGB32_FLOAT;
            triangles.vertex_stride = sizeof(Vertex);
            triangles.vertex_count = static_cast<u32>(model.vertices.size);
            triangles.index_buffer = s_index_pool.GetBuffer();
            triangles.index_offset = (model.indices.offset + submesh.first_index) * sizeof(u32);
            triangles.index_count = submesh.index_count;

            builder->AddTriangles(triangles);
        }

        return builder;
    }

    // Creates the bottom level structure of the model, which the next frame builds.
    void CreateBottomLevel(u64 key)
    {
        s_acceleration_structures.bottom_levels[key] = CreateStructureStorage(RHI::GPUAccelerationStructureType::BottomLevel, CreateBottomLevelBuilder(s_models.at(key))->GetSizes(), "BLAS");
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
        ensure(existing != s_shaders.end(), "The shader %016llx is not loaded", id);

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

    std::vector<TextureResource> textures;
    std::vector<BufferResource> buffers;
    std::vector<PassRecord> passes;
};

UploadBuffer& GetFrameUploadBuffer()
{
    return s_frame_upload.buffer;
}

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
            context.GetCommandList()->CopyBufferToBuffer(staging, context.GetBuffer(buffer), copy.size, copy.source, copy.target);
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

RHI::GPUCommandList* RenderPassContext::GetCommandList() const
{
    return command_list;
}

DrawList& RenderPassContext::GetDrawList()
{
    return *draw_list;
}

const Texture2D& RenderPassContext::GetTexture(TextureHandle texture) const
{
    return graph->ResolveTexture(texture);
}

RHI::GPUBuffer* RenderPassContext::GetBuffer(BufferHandle buffer) const
{
    return graph->ResolveBuffer(buffer);
}

ComputePassContext::ComputePassContext(
    RenderGraph& graph,
    RHI::GPUCommandList& command_list)
    : graph(&graph)
    , command_list(&command_list)
{
}

RHI::GPUCommandList* ComputePassContext::GetCommandList() const
{
    return command_list;
}

void ComputePassContext::Dispatch(
    const DispatchCommand& command,
    const UserBuffer& user_buffer)
{
    ensure(user_buffer.references.size() <= MaxUserBufferEntries);

    command_list->SetComputePipeline(command.pipeline);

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

const Texture2D& ComputePassContext::GetTexture(TextureHandle texture) const
{
    return graph->ResolveTexture(texture);
}

RHI::GPUBuffer* ComputePassContext::GetBuffer(BufferHandle buffer) const
{
    return graph->ResolveBuffer(buffer);
}

CopyPassContext::CopyPassContext(
    RenderGraph& graph,
    RHI::GPUCommandList& command_list)
    : graph(&graph)
    , command_list(&command_list)
{
}

RHI::GPUCommandList* CopyPassContext::GetCommandList() const
{
    return command_list;
}

const Texture2D& CopyPassContext::GetTexture(TextureHandle texture) const
{
    return graph->ResolveTexture(texture);
}

RHI::GPUBuffer* CopyPassContext::GetBuffer(BufferHandle buffer) const
{
    return graph->ResolveBuffer(buffer);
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

// Builds the bottom level structures of the models loaded since the last frame, one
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
        RHI::GPUCommandList* command_list = context.GetCommandList();
        RHI::GPUBuffer* scratch_buffer = context.GetBuffer(scratch);

        for (const u64 key : s_acceleration_structures.pending)
        {
            StructureStorage& bottom_level = s_acceleration_structures.bottom_levels.at(key);

            command_list->BuildAccelerationStructure(CreateBottomLevelBuilder(s_models.at(key)).get(), bottom_level.structure.get(), scratch_buffer);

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
        native_instance.blas = s_acceleration_structures.bottom_levels.at(instance.model).structure.get();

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

        context.GetCommandList()->BuildAccelerationStructure(s_acceleration_structures.top_level_builder.get(), s_acceleration_structures.top_level.structure.get(), context.GetBuffer(scratch));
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

            for (const DrawList::Entry& entry : pass.draw_list.entries)
            {
                const DrawCommand& command = entry.command;

                if (command.pipeline != bound_pipeline)
                {
                    state->command_list->SetGraphicsPipeline(command.pipeline);
                    bound_pipeline = command.pipeline;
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

                if (command.indirect_buffer != nullptr)
                {
                    // The GPU sizes indirect draws, so only their call is counted here.
                    ADD_COUNTER_STAT(BatchDrawCalls, 1);

                    const RHI::GPUBuffer* index_buffer = command.index_buffer != nullptr ? command.index_buffer : s_index_pool.GetBuffer();

                    if (index_buffer != bound_index_buffer)
                    {
                        state->command_list->SetIndexBuffer(index_buffer, 0);
                        bound_index_buffer = index_buffer;
                    }

                    state->command_list->DrawIndexedIndirectCount(
                        command.indirect_buffer,
                        command.indirect_offset,
                        command.count_buffer,
                        command.count_offset,
                        command.max_draw_count);
                }
                else if (command.index_buffer != nullptr)
                {
                    ADD_COUNTER_STAT(DrawCalls, 1);
                    ADD_COUNTER_STAT(Instances, static_cast<i32>(command.instance_count));
                    ADD_COUNTER_STAT(Vertices, static_cast<i32>(command.index_count * command.instance_count));
                    ADD_COUNTER_STAT(Triangles, static_cast<i32>(command.index_count / 3 * command.instance_count));

                    if (command.index_buffer != bound_index_buffer)
                    {
                        state->command_list->SetIndexBuffer(command.index_buffer, 0);
                        bound_index_buffer = command.index_buffer;
                    }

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

static bool RegisterTexture2D(Texture2D* texture);
static void UnregisterTexture2D(Texture2D* texture);

// Replaces the thumbnail texture under the key with one of the size, which FindTexture
// finds from now on. The texture it replaces goes once no frame in flight draws it.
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

    RHI::GPUTextureDesc desc = GetThumbnailDesc(width, height);
    desc.pool = s_memory_pools.textures.get();

    Texture2D texture;
    texture.image.reset(RHI::GetRHI()->CreateTexture(desc));
    texture.image->SetDebugName("Thumbnail");
    texture.sampler.reset(RHI::GetRHI()->CreateSampler(RHI::GPUSamplerDesc::LinearClamp()));

    Texture2D& entry = s_textures.emplace(key, std::move(texture)).first->second;

    if (!RegisterTexture2D(&entry))
    {
        Log::Printf("[Graphics] No descriptor is free for a stat thumbnail\n");
        s_textures.erase(key);

        return nullptr;
    }

    return &entry;
}

// Copies the thumbnails made as the frame began into their textures, before the passes
// of the frame, and gives their stats the textures. The pixels go through the staging
// buffer of the frame's slot, laid out as the RHI copies them.
static void AddThumbnailUploads()
{
    if (s_thumbnails.upload_count == 0)
    {
        return;
    }

    const u32 frame_slot = RHI::GetCurrentFrame();
    u64 size = 0;

    for (u32 index = 0; index < s_thumbnails.upload_count; ++index)
    {
        ThumbnailUpload& upload = s_thumbnails.uploads[index];
        upload.footprint = RHI::GetRHI()->GetTextureCopyFootprint(GetThumbnailDesc(upload.width, upload.height), 0, 0);

        const u64 alignment = upload.footprint.offset_alignment;
        upload.offset = (size + alignment - 1) / alignment * alignment;
        size = upload.offset + upload.footprint.size;
    }

    std::unique_ptr<RHI::GPUBuffer>& staging = s_thumbnails.staging[frame_slot];

    // The GPU finished with the buffer of the slot when BeginFrame acquired it.
    if (s_thumbnails.staging_size[frame_slot] < size)
    {
        staging.reset(RHI::GetRHI()->CreateBuffer(RHI::GPUBufferDesc::UploadBuffer(size)));
        staging->SetDebugName("Thumbnails");
        s_thumbnails.staging_size[frame_slot] = size;
    }

    u8* destination = static_cast<u8*>(staging->Lock());

    for (u32 index = 0; index < s_thumbnails.upload_count; ++index)
    {
        const ThumbnailUpload& upload = s_thumbnails.uploads[index];
        const u64 row_size = static_cast<u64>(upload.width) * 4;

        for (u32 row = 0; row < upload.height; ++row)
        {
            std::memcpy(destination + upload.offset + row * upload.footprint.row_pitch, upload.pixels.data() + row * row_size, row_size);
        }
    }

    staging->Unlock();

    RenderGraph& graph = *s_frame.graph;

    for (u32 index = 0; index < s_thumbnails.upload_count; ++index)
    {
        const ThumbnailUpload& upload = s_thumbnails.uploads[index];

        const auto [entry, inserted] = s_thumbnails.textures.try_emplace(upload.key);
        const bool fresh = inserted || entry->second != std::pair(upload.width, upload.height);

        Texture2D* texture = fresh ? CreateThumbnailTexture(upload.key, upload.width, upload.height) : &s_textures.at(upload.key);

        if (texture == nullptr)
        {
            s_thumbnails.textures.erase(entry);
            continue;
        }

        entry->second = { upload.width, upload.height };

        // A new texture has nothing to keep, and the copy writes all of it.
        const TextureHandle handle = graph.ImportTexture(
            "Thumbnail" + std::to_string(index),
            *texture,
            fresh ? RHI::GPUTextureLayout::Undefined : RHI::GPUTextureLayout::ShaderReadOnly,
            RHI::GPUTextureLayout::ShaderReadOnly);

        const TextureUse texture_use{ handle, RHI::GPUTextureLayout::TransferDst, ResourceUsage::Write };

        PassDesc pass_desc;
        pass_desc.info = { "Thumbnail", true };
        pass_desc.textures = { &texture_use, 1 };

        graph.AddCopyPass(pass_desc, [buffer = staging.get(), offset = upload.offset, image = texture->image.get(), width = upload.width, height = upload.height](CopyPassContext& context)
        {
            context.GetCommandList()->CopyBufferToTexture(buffer, offset, image, width, height, 0, 0);
        });

        upload.stat->SetThumbnail(upload.image, { upload.key, upload.width, upload.height });
    }
}

bool BeginFrame()
{
    if (s_frame.swapchain_stale)
    {
        // A minimized window has no surface to draw to. The swapchain stays stale
        // until the window is restored, and the frame is skipped meanwhile.
        const Vector2i framebuffer_size = s_frame.window->GetFramebufferSize();
        if (framebuffer_size.x == 0 || framebuffer_size.y == 0)
        {
            return false;
        }

        s_frame.swapchain->ResizeBackBuffers();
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

    AddThumbnailUploads();

    return true;
}

static void AddStatImageReadbacks(RenderGraphState& state);

// Adds the read-back the C bridge asked for after the passes of the frame.
static void AddRequestedReadback(RenderGraphState& state)
{
    if (!s_readback.requested)
    {
        return;
    }

    s_readback.requested = false;

    if (IsReadingBackLatest())
    {
        Log::Printf("[Graphics] The frame reads back a texture already\n");
        return;
    }

    if (s_readback.requested_back_buffer)
    {
        // The graph knows the back buffer under the name the frame imported it as.
        const RHI::GPUTexture* back_buffer = s_frame.swapchain->GetBackBufferTexture();

        for (const TextureResource& texture : state.textures)
        {
            if (texture.imported && GetTextureImage(texture) == back_buffer)
            {
                const Vector2i size = s_frame.swapchain->GetBackBufferSize();

                RequestReadback(texture.handle, RHI::GPUTextureDesc::Texture2D(
                    BackBufferFormat,
                    static_cast<u32>(size.x),
                    static_cast<u32>(size.y),
                    RHI::GPUTextureFlag::RenderTarget | RHI::GPUTextureFlag::TransferSrc));
                return;
            }
        }

        Log::Printf("[Graphics] The frame did not import the back buffer to read back\n");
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

    AddRequestedReadback(*s_frame.graph->state);
    AddStatImageReadbacks(*s_frame.graph->state);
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

// Copies the first mip of the texture, whose image the caller resolved, into a read-back
// buffer of the frame's slot after the passes added before it, for the image of the stat,
// or for GetLatestReadback without one.
static void AddReadbackCopy(TextureHandle texture, RHI::GPUTexture* image, const RHI::GPUTextureDesc& desc, StatImageArray* stat, u32 stat_image)
{
    std::vector<ReadbackCopy>& copies = s_readback.slots[RHI::GetCurrentFrame()].copies;

    // BeginFrame took every copy of the slot, so the copies this frame added are the only
    // ones pending.
    u32 index = 0;

    while (index < copies.size() && copies[index].pending)
    {
        ++index;
    }

    if (index == copies.size())
    {
        copies.emplace_back();
    }

    ReadbackCopy& copy = copies[index];
    copy.footprint = RHI::GetRHI()->GetTextureCopyFootprint(desc, 0, 0);

    // The GPU finished with the buffer of the slot when BeginFrame acquired it.
    if (copy.buffer_size < copy.footprint.size)
    {
        copy.buffer.reset(RHI::GetRHI()->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(copy.footprint.size)));
        copy.buffer->SetDebugName("Readback");
        copy.buffer_size = copy.footprint.size;
    }

    copy.readback.width = desc.width;
    copy.readback.height = desc.height;
    copy.readback.format = desc.format;
    copy.readback.frame = RHI::GetFrameCounter();
    copy.stat = stat;
    copy.image = stat_image;
    copy.pending = true;

    RenderGraph& graph = *s_frame.graph;

    // The graph takes a buffer imported under a name it has as the same one, so each copy
    // has its own.
    const BufferHandle buffer = graph.ImportBuffer(
        "Readback" + std::to_string(index),
        copy.buffer.get(),
        RHI::GPUAccessType::TransferDst,
        RHI::GPUAccessType::TransferDst);

    const TextureUse texture_use{ texture, RHI::GPUTextureLayout::TransferSrc, ResourceUsage::Read };
    const BufferUse buffer_use{ buffer, RHI::GPUAccessType::TransferDst, ResourceUsage::Write };

    PassDesc pass_desc;
    pass_desc.info = { "Readback", true };
    pass_desc.textures = { &texture_use, 1 };
    pass_desc.buffers = { &buffer_use, 1 };

    graph.AddCopyPass(pass_desc, [image, buffer, width = desc.width, height = desc.height](CopyPassContext& context)
    {
        context.GetCommandList()->CopyTextureToBuffer(image, width, height, 0, 0, context.GetBuffer(buffer), 0);
    });
}

void RequestReadback(TextureHandle texture, const RHI::GPUTextureDesc& desc)
{
    ensure(s_frame.active);
    ensure(desc.flags & RHI::GPUTextureFlag::TransferSrc);

    // GetLatestReadback gives one copy, so a frame requests one.
    ensure(!IsReadingBackLatest());

    // Imported back buffers are raw images, which the pass context does not resolve.
    RHI::GPUTexture* image = GetTextureImage(s_frame.graph->state->textures[texture.index]);

    AddReadbackCopy(texture, image, desc, nullptr, 0);
}

// Reads back the images of the image array stats shown, which the frame created, after
// every pass. A thumbnail that has not arrived yet takes its size from its image already, so
// an overlay can make room for it.
static void AddStatImageReadbacks(RenderGraphState& state)
{
    for (StatBase* stat : Stats::GetStats())
    {
        if (stat->GetType() != StatType::ImageArray || !stat->GetGroup().IsEnabled())
        {
            continue;
        }

        StatImageArray& images = static_cast<StatImageArray&>(*stat);

        for (u32 index = 0; index < images.GetImages().size(); ++index)
        {
            const StatImage& image = images.GetImages()[index];
            const TextureResource* texture = state.FindTexture(image.texture);

            // A frame may leave a texture out, as when the pass that draws it is off.
            if (texture == nullptr || !texture->owned_texture)
            {
                continue;
            }

            const RHI::GPUTextureDesc& desc = texture->desc;

            if (!CanMakeThumbnail(desc.format) || desc.sample_count != 1 || !(desc.flags & RHI::GPUTextureFlag::TransferSrc))
            {
                if (s_thumbnails.reported.insert(GetThumbnailKey(images, index)).second)
                {
                    Log::Printf("[Graphics] The stat image %s cannot be read back from the texture %s\n", image.name, image.texture);
                }

                continue;
            }

            AddReadbackCopy(texture->handle, GetTextureImage(*texture), desc, &images, index);

            StatImageArray::Thumbnail thumbnail = images.GetThumbnail(index);

            if (thumbnail.texture == 0)
            {
                std::tie(thumbnail.width, thumbnail.height) = GetThumbnailSize(desc.width, desc.height);
                images.SetThumbnail(index, thumbnail);
            }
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

    texture->texture_index = InvalidResourceIndex;
    texture->sampler_index = InvalidResourceIndex;
    texture->image.reset();
    texture->sampler.reset();
}

RHI::GPUSwapchain* GetSwapchain()
{
    return s_frame.swapchain;
}

Viewport GetViewport()
{
    return { Application::Get().GetMainWindow()->GetFramebufferSize() };
}

const GraphicsPipeline& GetPipeline(const GraphicsPipelineKey& key)
{
    const auto existing = s_pipeline_cache.entries.find(key);
    if (existing != s_pipeline_cache.entries.end())
    {
        return existing->second;
    }

    return s_pipeline_cache.entries.emplace(key, CreateGraphicsPipeline(key)).first->second;
}

const ComputePipeline& GetComputePipeline(u64 compute_shader)
{
    const auto existing = s_pipeline_cache.compute_entries.find(compute_shader);
    if (existing != s_pipeline_cache.compute_entries.end())
    {
        return existing->second;
    }

    return s_pipeline_cache.compute_entries.emplace(compute_shader, CreateComputePipeline(compute_shader)).first->second;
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

// Uploads the mesh asset into the geometry pools on the transfer queue. The task
// finishes once the GPU has the model, which is only found under the key from
// then on.
static Task<void> LoadModel(u64 key, const Mesh& mesh, const BulkReader& bulk)
{
    Model model;
    model.vertices = s_vertex_pool.Allocate(mesh.vertex_count);
    model.indices = s_index_pool.Allocate(mesh.index_count);
    model.aabb = mesh.aabb;
    model.submeshes = mesh.submeshes;

    for (const MaterialSlot& slot : mesh.material_slots)
    {
        model.materials.push_back(slot.material);
    }

    const u64 vertex_size = static_cast<u64>(mesh.vertex_count) * sizeof(Vertex);
    const u64 index_size = static_cast<u64>(mesh.index_count) * sizeof(u32);

    // The vertices and indices are read from the file straight into the ring.
    Upload* upload = co_await AllocateUpload(mesh.geometry.size);
    co_await bulk.Read(mesh.geometry, s_upload_queue.ring_data + upload->offset);

    // The pools are shared by both queues, so the copies need no handover. The
    // frame waiting for the fence is what orders its draws after them.
    RHI::GPUCommandList* command_list = co_await RecordUpload{ *upload };
    command_list->CopyBufferToBuffer(s_upload_queue.ring_buffer.get(), s_vertex_pool.GetBuffer(), vertex_size, upload->offset, model.vertices.offset * sizeof(Vertex));
    command_list->CopyBufferToBuffer(s_upload_queue.ring_buffer.get(), s_index_pool.GetBuffer(), index_size, upload->offset + vertex_size, model.indices.offset * sizeof(u32));

    co_await WaitForUpload{ upload->value };

    // The next frame waits for all the GPU has uploaded so far, which includes
    // this upload.
    s_upload_queue.acquire_value = s_upload_queue.fence->GetCompletedValue();

    // A model already loaded under the key gives back its ranges of the pools
    // before it is replaced, once the GPU is done reading them.
    UnloadModel(key);

    s_models.emplace(key, std::move(model));

    if (RHI::GetRHI()->GetAdapater().raytracing_support)
    {
        CreateBottomLevel(key);
    }
}

void UnloadModel(u64 key)
{
    const auto existing = s_models.find(key);
    if (existing == s_models.end())
    {
        return;
    }

    RHI::GetRHI()->WaitIdle();

    s_acceleration_structures.bottom_levels.erase(key);
    std::erase(s_acceleration_structures.pending, key);

    s_vertex_pool.Free(existing->second.vertices);
    s_index_pool.Free(existing->second.indices);

    s_models.erase(existing);
}

u64 GetIndexPoolAddress()
{
    return s_index_pool.GetBuffer()->GetVirtualAddress();
}

u64 GetVertexPoolAddress()
{
    return s_vertex_pool.GetBuffer()->GetVirtualAddress();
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
    s_thumbnails = ThumbnailState();
    s_acceleration_structures = AccelerationStructures();
    s_models.clear();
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

    // Every resource in the pools is gone by now, which they have to be first.
    s_memory_pools = MemoryPools();
}

const Model* FindModel(u64 key)
{
    const auto existing = s_models.find(key);

    return existing != s_models.end() ? &existing->second : nullptr;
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
    co_await LoadModel(id, mesh, bulk);

    Log::Printf("[Asset] Loaded %s on the GPU\n", bulk.path.c_str());

    co_return true;
}

void Mesh::OnUnloaded(u64 id)
{
    UnloadModel(id);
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

class GraphicsModule final : public IModule
{
public:
    std::string_view GetName() const override
    {
        return "GraphicsModule";
    }

    void Init() override
    {
        OSWindow* window = Application::Get().GetMainWindow();
        const Vector2i extent = window->GetFramebufferSize();

        RHI::GPUSwapchainDesc swapchain_desc;
        swapchain_desc.backbuffer_count = RHI::CONCURRENT_FRAME_COUNT;
        swapchain_desc.backbuffer_format = BackBufferFormat;
        swapchain_desc.backbuffer_width = static_cast<u32>(extent.x);
        swapchain_desc.backbuffer_height = static_cast<u32>(extent.y);
        swapchain_desc.present_mode = GetPresentMode(window->GetVSyncMode());
        swapchain_desc.window_platform.hwnd = static_cast<HWND>(window->GetNativeWindowHandle());

        s_frame.window = window;
        s_frame.resize_handle = window->on_window_resize_multicast.Add([](Vector2i size)
        {
            s_frame.swapchain_stale = true;
        });

        // The swapchain is rebuilt with the new mode at the start of the next frame.
        s_frame.vsync_handle = window->on_vsync_changed_multicast.Add([](EVSyncMode mode)
        {
            s_frame.swapchain->SetPresentMode(GetPresentMode(mode));
            s_frame.swapchain_stale = true;
        });

        s_frame.swapchain = RHI::GetRHI()->CreateSwapchain(swapchain_desc);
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

        // White leaves a material's factor as it is, and the flat normal points straight
        // out of the surface in tangent space. Their one texel is written into the
        // ring where a bitmap asset reads its texels from the file.
        Bitmap bitmap;
        bitmap.width = 1;
        bitmap.height = 1;
        bitmap.format = BitmapFormat::RGBA8;
        bitmap.mip_count = 1;
        bitmap.texels.size = 4;

        const u8 white[] = { 255, 255, 255, 255 };
        const u8 flat_normal[] = { 128, 128, 255, 255 };

        // The defaults are loaded before any frame, so every material finds them.
        TextureUpload white_upload = RunBlocking(BeginTextureUpload(bitmap), JobLane::Main);
        memcpy(white_upload.texels, white, sizeof(white));
        RunBlocking(EndTextureUpload(DefaultTextureKey, bitmap, std::move(white_upload)), JobLane::Main);

        TextureUpload flat_normal_upload = RunBlocking(BeginTextureUpload(bitmap), JobLane::Main);
        memcpy(flat_normal_upload.texels, flat_normal, sizeof(flat_normal));
        RunBlocking(EndTextureUpload(DefaultNormalTextureKey, bitmap, std::move(flat_normal_upload)), JobLane::Main);
    }

    void Shutdown() override
    {
        ShutdownGraphics();
    }
};

IModule* GetGraphicsModule()
{
    static GraphicsModule module;
    return &module;
}

// The C bridge of the graphics module, declared in Graphics.h. Requests are taken at the
// end of the next frame.
extern "C"
{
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
}
