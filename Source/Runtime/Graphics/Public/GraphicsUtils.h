#pragma once

#include <algorithm>
#include <array>
#include <coroutine>
#include <cstddef>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Assertion.h>
#include <Delegate.h>
#include <Hash.h>
#include <Window.h>

#include "GraphicsTypes.h"

inline constexpr u32 TextureSlotStride = 2;

inline constexpr u64 DefaultTextureKey = HashName("DefaultTexture");
inline constexpr u64 StatThumbnailShaderKey = HashName("Rocket/Shaders/StatThumbnail.comp.shader");
inline constexpr u64 FullscreenVertexShaderKey = HashName("Rocket/Shaders/Fullscreen.vert.shader");
inline constexpr u64 GraphicsShaderKeys[] = { FullscreenVertexShaderKey, StatThumbnailShaderKey };

inline constexpr RHI::GPUFormat BackBufferFormat = RHI::GPUFormat::BGRA8_SRGB;

inline constexpr u32 MaxPushReferences = 16;

inline constexpr u32 AllBitmapFlags = static_cast<u32>(BitmapFlags::CpuReadable);

#if RK_HWRT
inline constexpr u64 HWRTInstanceSliceSize = static_cast<u64>(GRAPHICS_HWRT_MAX_INSTANCES) * RHI::ACCELERATION_STRUCTURE_INSTANCE_SIZE;
#endif

// Two values in one reference, as the indices of bindless textures ride in push data.
constexpr ShaderBufferReference PackReference(u32 first, u32 second)
{
    return { static_cast<u64>(first) | (static_cast<u64>(second) << 32) };
}

// The groups of the size that cover the count, as a dispatch over a texture takes them.
constexpr inline u32 GetGroupCount(u32 count, u32 group_size)
{
    return (count + group_size - 1) / group_size;
}

inline bool HasBitmapFlags(BitmapFlags flags, BitmapFlags wanted)
{
    return (static_cast<u32>(flags) & static_cast<u32>(wanted)) == static_cast<u32>(wanted);
}

// Four bytes a texel for RGBA8, and 16 a whole 4x4 block for BC5 and BC7.
inline u64 GetBitmapMipSize(const Bitmap& bitmap, u32 mip)
{
    const u64 width = (std::max)(bitmap.width >> mip, 1u);
    const u64 height = (std::max)(bitmap.height >> mip, 1u);

    return bitmap.format == BitmapFormat::RGBA8 ? width * height * 4 : ((width + 3) / 4) * ((height + 3) / 4) * 16;
}

inline u64 GetBitmapMipOffset(const Bitmap& bitmap, u32 mip)
{
    u64 offset = 0;

    for (u32 larger = 0; larger < mip; ++larger)
    {
        offset += GetBitmapMipSize(bitmap, larger);
    }

    return offset;
}

// Empty for a bitmap that keeps no texels or has no such mip.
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

void RetireGPUObject(void* object, void (*destroy)(void*));

template <typename T>
class GPUPtr
{
public:
    GPUPtr() = default;
    GPUPtr(std::nullptr_t)
    {
    }

    explicit GPUPtr(T* object)
        : object(object)
    {
    }

    ~GPUPtr()
    {
        Retire();
    }

    GPUPtr(GPUPtr&& other) noexcept
        : object(std::exchange(other.object, nullptr))
    {
    }

    GPUPtr& operator=(GPUPtr&& other) noexcept
    {
        if (this != &other)
        {
            Retire();
            object = std::exchange(other.object, nullptr);
        }

        return *this;
    }

    void reset(T* replacement = nullptr)
    {
        Retire();
        object = replacement;
    }

    T* get() const
    {
        return object;
    }

    T* operator->() const
    {
        return object;
    }

    T& operator*() const
    {
        return *object;
    }

    explicit operator bool() const
    {
        return object != nullptr;
    }

    bool operator==(std::nullptr_t) const
    {
        return object == nullptr;
    }

private:
    void Retire()
    {
        if (object != nullptr)
        {
            RetireGPUObject(object, [](void* retired)
            {
                delete static_cast<T*>(retired);
            });
        }
    }

    T* object = nullptr;
};

// The push constants of a draw or a dispatch.
class PushData
{
public:
    PushData() = default;

    PushData(std::initializer_list<ShaderBufferReference> values)
    {
        ensure(values.size() <= MaxPushReferences);
        std::copy(values.begin(), values.end(), references);
        count = static_cast<u32>(values.size());
    }

    void Add(ShaderBufferReference value)
    {
        ensure(count < MaxPushReferences);
        references[count++] = value;
    }

    std::span<const ShaderBufferReference> Get() const
    {
        return { references, count };
    }

private:
    ShaderBufferReference references[MaxPushReferences] = {};
    u32 count = 0;
};

// Hands out slots of a range, every stride-th one, in constant time.
class SlotAllocator
{
public:
    SlotAllocator(u32 begin, u32 count, u32 stride = 1);

    // InvalidResourceIndex when every slot is taken.
    u32 Allocate();
    void Release(u32 slot);

    u32 GetFreeCount() const
    {
        return static_cast<u32>(free.size());
    }

private:
    u32 begin;
    u32 stride;
    std::vector<u32> free;
    std::vector<bool> taken;
};

// Releases that wait until no frame the GPU may still be drawing can read what they free. Each
// runs once the frame it was added in is done. The frames only go forward.
class DeferredReleaseQueue
{
public:
    using Release = std::move_only_function<void()>;

    void Add(u64 frame, Release release);

    // Runs the releases added in the frame or before it, oldest first. A release may add another,
    // which waits for a later frame of its own.
    void RunUntil(u64 frame);

    // Runs every release, as when the GPU is idle.
    void RunAll();

    size_t GetCount() const
    {
        return releases.size();
    }

private:
    struct Entry
    {
        u64 frame;
        Release release;
    };

    std::deque<Entry> releases;
};

struct StringHash
{
    using is_transparent = void;

    size_t operator()(std::string_view text) const
    {
        return std::hash<std::string_view>{}(text);
    }
};

template <typename T>
using StringMap = std::unordered_map<std::string, T, StringHash, std::equal_to<>>;

// Memory the CPU writes and the GPU reads within a frame: push data, small per-frame buffers and
// the writes into buffer pools. Each frame in flight has a slice of its own, which a frame may
// only reuse once the GPU has finished the frame that last used it.
class FrameAllocator
{
public:
    struct Allocation
    {
        u8* data = nullptr;

        // From the start of the buffer.
        u64 offset = 0;

        ShaderBufferReference reference;
    };

    FrameAllocator() = default;
    ~FrameAllocator();

    FrameAllocator(const FrameAllocator&) = delete;
    FrameAllocator& operator=(const FrameAllocator&) = delete;

    void Initialize(u64 frame_capacity, RHI::GPUMemoryPool* pool = nullptr);
    void Reset();

    // Starts writing the slice of the frame slot from its beginning.
    void BeginFrame(u32 slot);

    // Empty when the slice has no room left.
    Allocation Allocate(u64 size, u64 alignment = 16);

    // The bytes as a shader reads them.
    ShaderBufferReference Upload(const void* data, u64 size, u64 alignment = 16);

    template <typename T>
    ShaderBufferReference Upload(std::span<const T> values)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        return Upload(values.data(), values.size_bytes(), (std::max<u64>)(alignof(T), 16));
    }

    template <typename T> requires std::is_trivially_copyable_v<T> && (!std::is_pointer_v<T>)
    ShaderBufferReference Upload(const T& value)
    {
        return Upload(std::span<const T>(&value, 1));
    }

    RHI::GPUBuffer* GetBuffer() const
    {
        return buffer.get();
    }

    u64 GetUsed() const
    {
        return offset;
    }

private:
    GPUPtr<RHI::GPUBuffer> buffer;
    u8* mapped = nullptr;
    u64 frame_capacity = 0;
    u64 slice_start = 0;
    u64 offset = 0;
};

// A GPU buffer handed out in blocks of items, which grows by moving into a larger buffer. Writes
// are queued and made by the frames that import the pool, a budget of bytes a frame.
class BufferPoolBase
{
public:
    BufferPoolBase() = default;
    ~BufferPoolBase();

    BufferPoolBase(const BufferPoolBase&) = delete;
    BufferPoolBase& operator=(const BufferPoolBase&) = delete;

    // A block of count items, which grows the buffer when no free place holds them. An empty block
    // for no items, or before Initialize.
    BlockAllocator::Block Allocate(u64 count);

    // Gives the block back once no frame the GPU may still be drawing can read it. An empty block
    // is left as it is.
    void Free(const BlockAllocator::Block& block);

    // Destroys the buffer once no frame reads it, drops the queued writes, and gives back every
    // block, which leaves the pool as it was before Initialize.
    void Reset();

    RHI::GPUBuffer* GetBuffer() const
    {
        return buffer.get();
    }

    // In items.
    u64 GetCapacity() const
    {
        return blocks.GetCapacity();
    }

    u64 GetHighWaterMark() const
    {
        return blocks.GetHighWaterMark();
    }

protected:
    // The description gives the buffer all but its size.
    void Initialize(u64 stride, u64 capacity, const RHI::GPUBufferDesc& desc, std::string_view name, BufferPoolMemory memory);

    void QueueWrite(const BlockAllocator::Block& block, u64 first, std::span<const u8> bytes);

private:
    friend class RenderGraph;

    struct PendingWrite
    {
        u64 offset;
        std::vector<u8> bytes;
    };

    struct RetiredBlock
    {
        u64 frame;
        BlockAllocator::Block block;
    };

    void Grow(u64 count);

    // Gives back the freed blocks no frame in flight reads any more.
    void Reclaim();

    GPUPtr<RHI::GPUBuffer> buffer;
    RHI::GPUBufferDesc desc;
    std::string name;
    u64 stride = 0;

    BlockAllocator blocks;

    // In the order they were freed, which is the order of their frames.
    std::deque<RetiredBlock> retired;

    BufferPoolMemory memory = BufferPoolMemory::Undefined;

    // The items the graph has zeroed.
    u64 zeroed = 0;

    // In the order they were queued, so a later write into the same bytes wins.
    std::deque<PendingWrite> pending;
};

template <typename T>
class BufferPool final : public BufferPoolBase
{
public:
    static_assert(std::is_trivially_copyable_v<T>);

    void Initialize(u64 capacity, const RHI::GPUBufferDesc& buffer_desc, std::string_view debug_name, BufferPoolMemory memory = BufferPoolMemory::Undefined)
    {
        BufferPoolBase::Initialize(sizeof(T), capacity, buffer_desc, debug_name, memory);
    }

    // Queues a write of the items into the block, from its first item on.
    void Upload(const BlockAllocator::Block& block, std::span<const T> items, u64 first = 0)
    {
        QueueWrite(block, first, std::span<const u8>(reinterpret_cast<const u8*>(items.data()), items.size_bytes()));
    }
};

class PipelineCache;
struct RenderGraphState;

// What a pass records with, while the graph executes it. A render pass draws, a compute pass
// dispatches and a copy pass fills and copies.
class PassContext
{
public:
    // The buffer as a shader reads it, from the offset in bytes.
    ShaderBufferReference GetReference(BufferHandle buffer, u64 offset = 0) const;

    const Texture2D& GetTexture(TextureHandle texture) const;

    void Draw(const DrawCommand& command, const PushData& push = {});
    void Dispatch(const DispatchCommand& command, const PushData& push = {});

    void FillBuffer(BufferHandle buffer, u64 offset, u64 size, u32 value);
    void CopyBuffer(BufferHandle source, BufferHandle target, u64 size, u64 source_offset = 0, u64 target_offset = 0);

private:
    friend class RenderGraph;
    friend RHI::GPUCommandList& GetPassCommandList(PassContext& context);
    friend void ExecuteGraph(RenderGraph& graph, RHI::GPUCommandList& command_list);

    PassContext(RenderGraph& graph, PassRecord& pass);

    RenderGraph& graph;
    PassRecord& pass;
};

using PassCallback = std::move_only_function<void(PassContext&)>;
using FullscreenPassCallback = std::move_only_function<PushData(PassContext&)>;

// The passes of a frame and the resources they read and write. Passes declare their uses, and
// the graph orders the barriers, culls the passes nothing needs, and keeps the resources it
// creates under their names from frame to frame.
class RenderGraph
{
public:
    RenderGraph();
    ~RenderGraph();

    RenderGraph(const RenderGraph&) = delete;
    RenderGraph& operator=(const RenderGraph&) = delete;

    // What the graph creates its resources in, writes pool updates through, and draws with.
    void Initialize(RHI::GPUMemoryPool* pool, FrameAllocator& upload, PipelineCache& pipelines);

    // Kept under the name across frames while the description is the same. Another description
    // replaces it once no frame in flight reads it.
    TextureHandle CreateTexture(std::string_view name, const RHI::GPUTextureDesc& desc, SamplerType sampler = SamplerType::LinearClamp);
    BufferHandle CreateBuffer(std::string_view name, const RHI::GPUBufferDesc& desc);

    // The same texture or buffer imported again in a frame is the same handle.
    TextureHandle ImportTexture(std::string_view name, Texture2D& texture, RHI::GPUTextureLayout initial_layout, RHI::GPUTextureLayout final_layout);
    TextureHandle ImportTexture(std::string_view name, RHI::GPUTexture& image, RHI::GPUTextureLayout initial_layout, RHI::GPUTextureLayout final_layout);
    BufferHandle ImportBuffer(std::string_view name, RHI::GPUBuffer& buffer, RHI::GPUAccessType initial_access, RHI::GPUAccessType final_access);

    // The buffer of the pool as it is this frame, as growing moves it, with passes that make the
    // writes queued into it first.
    BufferHandle ImportBuffer(std::string_view name, BufferPoolBase& pool, RHI::GPUAccessType initial_access, RHI::GPUAccessType final_access);

    void AddRenderPass(const RenderPassDesc& desc, PassCallback callback);
    void AddComputePass(const PassDesc& desc, PassCallback callback);
    void AddCopyPass(const PassDesc& desc, PassCallback callback);

    // The callback gives the push data of the triangle.
    void AddFullscreenPass(const FullscreenPassDesc& desc, FullscreenPassCallback callback);

    RenderGraphState& GetState()
    {
        return *state;
    }

private:
    friend class PassContext;

    std::unique_ptr<RenderGraphState> state;
};

// A few bytes of graph buffers, copied to the CPU each frame. A frame's bytes arrive once the GPU
// has finished it, CONCURRENT_FRAME_COUNT frames later.
class BufferReadback
{
public:
    BufferReadback() = default;
    ~BufferReadback();

    BufferReadback(const BufferReadback&) = delete;
    BufferReadback& operator=(const BufferReadback&) = delete;

    // Room for capacity bytes in a frame.
    void Initialize(u64 capacity, std::string_view name);

    // Frees the buffers once no frame in flight copies into them, and forgets what they held.
    void Reset();

    // Adds a pass that copies size bytes of the buffer from the offset, after what this frame
    // requested before. False when they do not fit in what is left of the frame's capacity.
    bool Request(RenderGraph& graph, BufferHandle source, u64 source_offset, u64 size);

    // The bytes of the newest frame the GPU has finished copying, in the order they were
    // requested, and the number of that frame. Empty until one has finished.
    std::span<const u8> GetLatest(u64& frame);

private:
    struct Slot
    {
        GPUPtr<RHI::GPUBuffer> buffer;
        u64 frame = ~0ull;
        u64 size = 0;
    };

    void Retire();

    std::string name;
    u64 capacity = 0;
    std::array<Slot, RHI::CONCURRENT_FRAME_COUNT> slots;

    std::vector<u8> latest;
    u64 latest_frame = ~0ull;
};

// A texture copied to the CPU, for the C request.
class TextureReadback
{
public:
    ~TextureReadback();

    void Reset();

    // Adds a pass that copies the texture after the passes before it. The description is the
    // texture's, which has TransferSrc. False when this frame requested a copy already.
    bool Request(RenderGraph& graph, TextureHandle texture, const RHI::GPUTextureDesc& desc);

    // The newest copy the GPU has finished, valid until the next call. False until one has.
    bool GetLatest(TextureReadbackImage& image);

private:
    struct Slot
    {
        GPUPtr<RHI::GPUBuffer> buffer;
        u64 buffer_size = 0;
        RHI::GPUTextureCopyFootprint footprint;
        TextureReadbackImage image;
        bool pending = false;
    };

    void Retire();

    std::array<Slot, RHI::CONCURRENT_FRAME_COUNT> slots;
    std::vector<u8> pixels;
    TextureReadbackImage latest;
    bool has_latest = false;
};

// Asset uploads on the transfer queue. Their staging memory is one ring buffer, mapped for good:
// an upload takes a block of it and gives the block back once the GPU has made its copies.
class StreamingUploader
{
public:
    struct Upload
    {
        // Where the block starts in the ring.
        u64 offset = 0;

        // How far the ring is taken up to the end of the block.
        u64 end = 0;

        // The fence value the copies signal, 0 until a flush records them.
        u64 value = 0;
    };

    // Suspends the upload until a flush records its batch, and resumes with the command list to
    // record its copies into. The caller then awaits WaitAwaiter{ upload.value } without
    // suspending in between, so the flush submits its copies.
    struct RecordAwaiter
    {
        Upload& upload;

        bool await_ready() const noexcept
        {
            return false;
        }

        void await_suspend(std::coroutine_handle<> coroutine) const;
        RHI::GPUCommandList* await_resume() const;
    };

    // Resumes once the GPU has signalled the value, in a later pump of the main thread, never in
    // place, so a coroutine waiting for ring space lets the uploads that hold it progress first.
    struct WaitAwaiter
    {
        u64 value;

        bool await_ready() const noexcept
        {
            return false;
        }

        void await_suspend(std::coroutine_handle<> coroutine) const;
        void await_resume() const;
    };

    void Initialize(RHI::GPUMemoryPool* pool);
    void Shutdown();

    // Takes a block of the ring, waiting for uploads in flight to free room.
    Task<Upload*> Allocate(u64 size);

    u8* GetData(const Upload& upload) const
    {
        return ring_data + upload.offset;
    }

    RHI::GPUBuffer* GetRing() const
    {
        return ring.get();
    }

    // A texture the next frame takes over from the transfer queue with the barrier.
    void AddAcquire(const RHI::GPUTextureBarrier& acquire);

    // Makes the next frame wait for every upload the GPU has finished, as buffer copies need no
    // handover.
    void MarkUploaded();

    void ForgetAcquires(const RHI::GPUTexture* image);

    // Makes the frame wait for every finished upload and take over its textures.
    void Acquire(RHI::GPUCommandList& command_list);

private:
    struct Waiter
    {
        u64 value;
        std::coroutine_handle<> coroutine;
    };

    void Retire();
    static void Poll(void*);
    Task<void> Flush();

    GPUPtr<RHI::GPUBuffer> ring;
    u8* ring_data = nullptr;

    // How far blocks have been taken and given back, counted from the start of the first lap.
    u64 head = 0;
    u64 tail = 0;

    // In the order their blocks were taken, which is the order they are given back in.
    std::deque<Upload> uploads;

    std::unique_ptr<RHI::GPUFence> fence;
    u64 last_value = 0;

    // The batch that signals a value records into the list at the value modulo the count.
    std::array<std::unique_ptr<RHI::GPUCommandList>, GRAPHICS_UPLOAD_COMMAND_LIST_COUNT> command_lists;

    // The uploads waiting for the next flush to record their copies.
    std::vector<std::coroutine_handle<>> recorders;

    std::vector<Waiter> waiters;
    bool polling = false;

    std::vector<RHI::GPUTextureBarrier> acquires;
    u64 acquire_value = 0;
};

// Pipelines by key, which are built when first asked for and rebuilt after their shaders reload.
class PipelineCache
{
public:
    GraphicsPipelineHandle GetGraphics(const GraphicsPipelineKey& key);
    ComputePipelineHandle GetCompute(u64 compute_shader);

    const RHI::GPUGraphicsPipeline* Resolve(GraphicsPipelineHandle handle);
    const RHI::GPUComputePipeline* Resolve(ComputePipelineHandle handle);

    bool AddShader(u64 id, const Shader& shader);
    void RemoveShader(u64 id);
    bool HasShader(u64 id) const
    {
        return shaders.contains(id);
    }

    void Clear();

private:
    struct KeyHash
    {
        size_t operator()(const GraphicsPipelineKey& key) const;
    };

    struct GraphicsEntry
    {
        GraphicsPipelineKey key;
        GPUPtr<RHI::GPUGraphicsPipeline> pipeline;
        bool stale = true;
    };

    struct ComputeEntry
    {
        u64 shader = 0;
        GPUPtr<RHI::GPUComputePipeline> pipeline;
        bool stale = true;
    };

    std::unordered_map<u64, GPUPtr<RHI::GPUShader>> shaders;

    std::vector<GraphicsEntry> graphics;
    std::unordered_map<GraphicsPipelineKey, u32, KeyHash> graphics_lookup;

    std::vector<ComputeEntry> compute;
    std::unordered_map<u64, u32> compute_lookup;
};

class MeshBuilder
{
public:
    MeshBuilder& AddTriangle(const Vertex& a, const Vertex& b, const Vertex& c);
    MeshBuilder& AddQuad(const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d);

    // One submesh over every face, drawn with material slot 0.
    Mesh Build() const;

    void Clear();

private:
    Mesh mesh;
};

// Meshes centered on the origin, of the extent and color.
class PrimitiveBuilder
{
public:
    PrimitiveBuilder& SetColor(Color32 color);
    PrimitiveBuilder& SetExtent(Vector3 extent);

    Mesh BuildTriangle() const;
    Mesh BuildQuad() const;
    Mesh BuildBox() const;

private:
    Color32 color;
    Vector3 extent = Vector3(1.0f, 1.0f, 1.0f);
};

// A texture shaders read through the bindless tables. Destroying it retires its slots and its
// image together.
struct Texture2D
{
    Texture2D() = default;
    ~Texture2D();

    Texture2D(Texture2D&& other) noexcept;
    Texture2D& operator=(Texture2D&& other) noexcept;

    GPUPtr<RHI::GPUTexture> image;

    u32 texture_index = InvalidResourceIndex;
    u32 sampler_index = InvalidResourceIndex;
    u32 storage_index = InvalidResourceIndex;

    bool IsValid() const;

private:
    void RetireSlots();
};

// A texture or buffer the graph creates, kept under its name from frame to frame at a stable
// address.
struct GraphTexture
{
    Texture2D texture;
    RHI::GPUTextureDesc desc;
    SamplerType sampler = SamplerType::LinearClamp;
    RHI::GPUTextureLayout layout = RHI::GPUTextureLayout::Undefined;
};

struct GraphBuffer
{
    GPUPtr<RHI::GPUBuffer> buffer;
    RHI::GPUBufferDesc desc;
    RHI::GPUAccessType access = RHI::GPUAccessType::Undefined;
};

struct RenderGraphState
{
    RHI::GPUMemoryPool* pool = nullptr;
    FrameAllocator* upload = nullptr;
    PipelineCache* pipelines = nullptr;

    // The bytes of buffer pool writes the frame has taken, out of GRAPHICS_POOL_WRITE_FRAME_BUDGET.
    u64 pool_write_bytes = 0;

    StringMap<std::unique_ptr<GraphTexture>> owned_textures;
    StringMap<std::unique_ptr<GraphBuffer>> owned_buffers;

    std::vector<TextureNode> textures;
    std::vector<BufferNode> buffers;
    std::vector<PassRecord> passes;
};

#if RK_HWRT
// An acceleration structure and the buffer it is built in. The structure is declared last, so it
// is retired first.
struct HWRTStorage
{
    GPUPtr<RHI::GPUBuffer> buffer;
    GPUPtr<RHI::GPUAccelerationStructure> structure;
    u64 scratch_size = 0;
};

struct HWRTState
{
    // The bottom level structure of each mesh under its key, and the keys the next frame builds.
    std::unordered_map<u64, HWRTStorage> bottom_levels;
    std::vector<u64> pending;

    HWRTStorage top_level;
    std::unique_ptr<RHI::GPUAccelerationStructureBuilder> top_level_builder;
    u32 top_level_index = InvalidResourceIndex;

    // A slice of instances for each frame in flight.
    GPUPtr<RHI::GPUBuffer> instance_buffer;
};
#endif

// A texture being uploaded, and its block of the ring, which its texels are written into mip
// after mip, the way a bitmap holds them.
struct TextureUpload
{
    Texture2D texture;
    StreamingUploader::Upload* upload = nullptr;
    u8* texels = nullptr;
};

// A texture the C functions asked to read back, which the end of the next frame copies.
struct ReadbackRequest
{
    TextureReadback readback;
    std::string texture;
    bool back_buffer = false;
    bool requested = false;
};

// Creates what Graphics holds, when the module starts, and destroys it when it stops.
void InitializeGraphics();
void ShutdownGraphics();

// Records and presents a frame, unless the swapchain has nothing to draw to.
void RenderGraphicsFrame();

RHI::GPUPresentMode GetPresentMode(EVSyncMode mode);

// Whether the GPU has finished the frame of the number.
bool IsFrameFinished(u64 frame);

StatCycle* GetGPUStat(const std::string& name);
std::vector<GPUTiming>& GetFrameGPUTimings();

void CreateSamplers();

// Takes the bindless slots of the texture: its view pair, its sampler and, for a storage texture,
// the storage view of mip 0.
bool RegisterTexture(Texture2D& texture, SamplerType sampler, bool storage);

// The image is UNORM with an sRGB view, so the material that samples it picks how its texels are
// read.
Task<TextureUpload> BeginTextureUpload(const Bitmap& bitmap);

// Finishes once the GPU has the texture, which is only found under the key from then on.
Task<bool> EndTextureUpload(u64 key, const Bitmap& bitmap, TextureUpload texture_upload);

Mesh AllocateMesh(const Mesh& mesh, u32 vertex_count, u32 index_count);

// The block holds the vertices, then the indices. The pools are shared by both queues, so the
// copies need no handover: the frame waiting for the fence orders its draws after them.
Task<void> UploadMesh(u64 key, Mesh mesh, StreamingUploader::Upload* upload);

// A block of the upload ring, for an asset streamed straight into it.
Task<StreamingUploader::Upload*> AllocateUpload(u64 size);
u8* GetUploadData(const StreamingUploader::Upload& upload);

bool AddShader(u64 key, const Shader& shader);
void RemoveShader(u64 key);

// The command list of the pass, for the passes Graphics records itself.
RHI::GPUCommandList& GetPassCommandList(PassContext& context);

void ResetGraph(RenderGraph& graph);
void ExecuteGraph(RenderGraph& graph, RHI::GPUCommandList& command_list);
void DestroyGraphResources(RenderGraph& graph);

// A texture the frame created under the name, or null.
const TextureNode* FindGraphTexture(RenderGraph& graph, std::string_view name);
TextureHandle GetGraphHandle(RenderGraph& graph, const TextureNode& node);
RHI::GPUTexture* GetGraphImage(RenderGraph& graph, TextureHandle texture);

void AddStatThumbnailPasses(RenderGraph& graph, FrameAllocator& upload);
void AddRequestedReadback(RenderGraph& graph, TextureHandle back_buffer);

#if RK_HWRT
void InitializeHWRT();
void ShutdownHWRT();
void CreateHWRTBottomLevel(u64 mesh);
void DestroyHWRTBottomLevel(u64 mesh);

// Builds the bottom levels of the meshes made resident since the last frame, one after the other
// in the scratch memory of the largest.
void AddHWRTBottomLevelPass(RenderGraph& graph);
#endif
