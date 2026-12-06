#pragma once

#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include <Delegate.h>
#include <Hash.h>
#include <Utils/BlockAllocator.h>

#include "GraphicsTypes.h"

struct RenderGraphState;
class RenderGraph;
class UploadBuffer;
class MeshBuilder;
class PrimitiveBuilder;

class DrawList
{
public:
    void Clear();
    void Reserve(u32 draw_count);

    void Add(const DrawCommand& command);
    void Add(const DrawCommand& command, const UserBuffer& user_buffer);

    u32 GetDrawCount() const;
    bool IsEmpty() const;

private:
    friend class RenderGraph;

    struct Entry
    {
        DrawCommand command;
        u32 reference_offset = 0;
        u32 reference_count = 0;
    };

    std::vector<Entry> entries;
    std::vector<ShaderBufferReference> references;
};

class RenderPassContext
{
public:
    RHI::GPUCommandList* GetCommandList() const;
    DrawList& GetDrawList();

    const Texture2D& GetTexture(TextureHandle texture) const;
    RHI::GPUBuffer* GetBuffer(BufferHandle buffer) const;

private:
    friend class RenderGraph;

    RenderPassContext(
        RenderGraph& graph,
        RHI::GPUCommandList& command_list,
        DrawList& draw_list);

    RenderGraph* graph = nullptr;
    RHI::GPUCommandList* command_list = nullptr;
    DrawList* draw_list = nullptr;
};

class ComputePassContext
{
public:
    RHI::GPUCommandList* GetCommandList() const;

    void Dispatch(
        const DispatchCommand& command,
        const UserBuffer& user_buffer);

    const Texture2D& GetTexture(TextureHandle texture) const;
    RHI::GPUBuffer* GetBuffer(BufferHandle buffer) const;

private:
    friend class RenderGraph;

    ComputePassContext(
        RenderGraph& graph,
        RHI::GPUCommandList& command_list);

    RenderGraph* graph = nullptr;
    RHI::GPUCommandList* command_list = nullptr;
};

class CopyPassContext
{
public:
    RHI::GPUCommandList* GetCommandList() const;

    const Texture2D& GetTexture(TextureHandle texture) const;
    RHI::GPUBuffer* GetBuffer(BufferHandle buffer) const;

private:
    friend class RenderGraph;

    CopyPassContext(
        RenderGraph& graph,
        RHI::GPUCommandList& command_list);

    RenderGraph* graph = nullptr;
    RHI::GPUCommandList* command_list = nullptr;
};

using RenderPassCallback = std::move_only_function<void(RenderPassContext&)>;
using ComputePassCallback = std::move_only_function<void(ComputePassContext&)>;
using CopyPassCallback = std::move_only_function<void(CopyPassContext&)>;

class RenderGraph
{
public:
    static RenderGraph& Get();

    explicit RenderGraph(RHI::GPUCommandList* command_list);
    ~RenderGraph();

    RenderGraph(const RenderGraph&) = delete;
    RenderGraph& operator=(const RenderGraph&) = delete;

    void Reset();

    TextureHandle CreateTexture(
        std::string_view name,
        const RHI::GPUTextureDesc& texture_desc,
        const RHI::GPUSamplerDesc& sampler_desc = RHI::GPUSamplerDesc::LinearClamp());

    BufferHandle CreateBuffer(
        std::string_view name,
        const RHI::GPUBufferDesc& buffer_desc);

    TextureHandle ImportTexture(
        std::string_view name,
        Texture2D& texture,
        RHI::GPUTextureLayout initial_layout,
        RHI::GPUTextureLayout final_layout);

    TextureHandle ImportTexture(
        std::string_view name,
        RHI::GPUTexture* texture,
        RHI::GPUTextureLayout initial_layout,
        RHI::GPUTextureLayout final_layout);

    BufferHandle ImportBuffer(
        std::string_view name,
        RHI::GPUBuffer* buffer,
        RHI::GPUAccessType initial_access,
        RHI::GPUAccessType final_access);

    void AddRenderPass(
        const RenderPassDesc& desc,
        RenderPassCallback callback);

    void AddComputePass(
        const PassDesc& desc,
        ComputePassCallback callback);

    void AddCopyPass(
        const PassDesc& desc,
        CopyPassCallback callback);

    // Imported on first use in a frame. EndFrame presents it either way.
    TextureHandle GetBackBuffer();

    // Builds the top level acceleration structure of the models the instances name,
    // which have to be loaded, once a frame, and builds the bottom level structures
    // of the models loaded since. Only with RHI::GPUAdapter::raytracing_support.
    TopLevelAS BuildTopLevelAS(std::span<const TopLevelInstance> instances);

private:
    friend bool EndFrame();
    friend void RequestReadback(TextureHandle texture, const RHI::GPUTextureDesc& desc);
    friend void AddBufferUploadPass(BufferHandle buffer, u64 budget, std::vector<u64>& copied);

    friend class RenderPassContext;
    friend class ComputePassContext;
    friend class CopyPassContext;

    void Execute();

    const Texture2D& ResolveTexture(TextureHandle texture) const;
    RHI::GPUBuffer* ResolveBuffer(BufferHandle buffer) const;

    std::unique_ptr<RenderGraphState> state;
};

bool BeginFrame();
bool EndFrame();
UploadBuffer& GetFrameUploadBuffer();

// Broadcast by the graphics tick between BeginFrame and EndFrame, to add the passes of the frame.
extern MulticastDelegate<void(RenderGraph&)> OnRecordFrame;

// Runs the release once no frame the GPU may still be drawing can read what it frees: at the
// start of the frame CONCURRENT_FRAME_COUNT frames after the one it was called in. It can free
// anything, as a block of a buffer given back to its allocator, or a GPU resource moved into it.
// Whatever it uses has to live until it runs. Those still waiting run at ShutdownGraphics, once
// the GPU is idle. Call it on the thread that runs the frames.
void DeferRelease(std::move_only_function<void()> release);

// The most bytes that the copies of AddBufferUploadPass take in one frame, of every buffer
// together. A copy larger than this is never queued.
inline constexpr u64 BufferUploadFrameCapacity = 8ull * 1024 * 1024;

// Queues a copy of the bytes into the buffer from the offset, which a frame makes once its
// AddBufferUploadPass for the buffer has room for it. The bytes are kept until then. The copies
// into a buffer are made in the order they were queued. Returns the id of the copy, or 0 when it
// is larger than BufferUploadFrameCapacity. Call it on the thread that runs the frames.
u64 QueueBufferUpload(RHI::GPUBuffer* buffer, u64 offset, std::span<const u8> bytes);

// Takes the copy out of the queue, which a caller does before it gives the bytes it was to write
// into to anything else. False when a frame has made the copy already, or it was cancelled.
bool CancelBufferUpload(u64 id);

// Takes every copy into the buffer out of the queue, as when the buffer goes.
void CancelBufferUploads(RHI::GPUBuffer* buffer);

// Adds a copy pass to the frame that makes the oldest copies queued into the buffer, which the
// frame imported as the handle, while they fit in the budget and in what is left of
// BufferUploadFrameCapacity this frame. The copies that do not fit wait for a later frame, and so
// do those after them. The passes added after it see what it copied. Adds the ids of the copies
// it makes to copied, and adds no pass when it makes none.
void AddBufferUploadPass(BufferHandle buffer, u64 budget, std::vector<u64>& copied);

// A GPU buffer of items of one size, handed out in blocks of items. When a block does not fit, the
// buffer is moved into one larger by half at least, with the GPU idle. Every block stays where it
// was, and the copies queued into the buffer go to the new one, but the buffer and its address are
// not the same any more, so a frame looks them up as it records. BufferPool is the typed face of
// it. Call it on the thread that runs the frames.
class BufferPoolBase
{
public:
    BufferPoolBase() = default;

    BufferPoolBase(const BufferPoolBase&) = delete;
    BufferPoolBase& operator=(const BufferPoolBase&) = delete;

    // A block of count items, which grows the buffer when no free place holds them. An empty
    // block for no items, or before Initialize.
    BlockAllocator::Block Allocate(u64 count);

    // Gives the block back at once, so it must be that no frame the GPU may still be drawing reads
    // it: free it from DeferRelease, or with the GPU idle. An empty block is left as it is.
    void Free(const BlockAllocator::Block& block);

    // Destroys the buffer, with the copies queued into it, and gives back every block, which
    // leaves the pool as it was before Initialize.
    void Reset();

    RHI::GPUBuffer* GetBuffer() const { return buffer.get(); }

    // In items.
    u64 GetCapacity() const { return blocks.GetCapacity(); }
    u64 GetUsedCount() const { return blocks.GetUsedSize(); }

    // The end of the furthest block the pool has handed out.
    u64 GetHighWaterMark() const { return blocks.GetHighWaterMark(); }

protected:
    // Creates the buffer, of capacity items of stride bytes, from the description but its size,
    // which a grown buffer is created from too.
    void Initialize(u64 stride, u64 capacity, const RHI::GPUBufferDesc& desc, std::string_view name);

    // Queues a copy of the bytes into the block from its first item, as QueueBufferUpload does.
    u64 QueueUpload(const BlockAllocator::Block& block, u64 first, std::span<const u8> bytes);

private:
    // Moves the buffer into a new one with room for count more items.
    void Grow(u64 count);

    std::unique_ptr<RHI::GPUBuffer> buffer;
    BlockAllocator blocks;
    RHI::GPUBufferDesc desc;
    std::string name;
    u64 stride = 0;

    // Signals the copy into a grown buffer, which the graphics queue waits for.
    std::unique_ptr<RHI::GPUFence> fence;
    u64 fence_value = 0;
};

template <typename T>
class BufferPool final : public BufferPoolBase
{
public:
    static_assert(std::is_trivially_copyable_v<T>);

    // Room for capacity items at first. The description gives the buffer all but its size.
    void Initialize(u64 capacity, const RHI::GPUBufferDesc& buffer_desc, std::string_view debug_name)
    {
        BufferPoolBase::Initialize(sizeof(T), capacity, buffer_desc, debug_name);
    }

    // Queues a copy of the items into the block, from its first item on, which a frame makes once
    // its AddBufferUploadPass for the buffer has room for it. Returns the id of the copy, which
    // CancelBufferUpload takes, or 0 when it is larger than BufferUploadFrameCapacity.
    u64 Upload(const BlockAllocator::Block& block, std::span<const T> items, u64 first = 0)
    {
        return QueueUpload(block, first, std::span<const u8>(reinterpret_cast<const u8*>(items.data()), items.size_bytes()));
    }
};

// A texture the GPU copied for the CPU, with its rows packed tightly. The pixels
// stay valid until the next BeginFrame.
struct TextureReadback
{
    u32 width = 0;
    u32 height = 0;
    RHI::GPUFormat format = RHI::GPUFormat::Unknown;

    // The frame the copy was requested in.
    u64 frame = 0;

    std::span<const u8> pixels;
};

// Copies the first mip of the texture to the CPU after the passes added before it,
// once a frame. The desc describes the texture, since an imported one has no
// description in the graph, and it has the TransferSrc flag.
void RequestReadback(TextureHandle texture, const RHI::GPUTextureDesc& desc);

// The newest copy the GPU has finished, which arrives as the slot of the frame
// that requested it comes round again, CONCURRENT_FRAME_COUNT frames later.
bool GetLatestReadback(TextureReadback& readback);

void ShutdownGraphics();

RHI::GPUSwapchain* GetSwapchain();
Viewport GetViewport();

// Sets the extent, in pixels, the back buffers are made at from the next frame on. The
// main window sets it as it is resized. Without a window, the host sets it before the
// graphics module starts, and whenever its view of the frames is resized. An extent of
// zero skips the frames, as a minimized window does. The viewport is the extent the back
// buffers have.
void SetBackBufferExtent(Vector2i extent);

const GraphicsPipeline& GetPipeline(const GraphicsPipelineKey& key);
const ComputePipeline& GetComputePipeline(u64 compute_shader);

// The textures of loaded bitmaps, under the IDs of their assets. A texture is only
// found once the GPU has it.
void UnloadTexture(u64 key);
const Texture2D* FindTexture(u64 key);

// The keys of the 1x1 textures a material map without a bitmap samples, which
// are loaded before any frame. White leaves the factor of the map as it is, and
// the normal is flat in tangent space.
constexpr u64 DefaultTextureKey = HashName("DefaultTexture");
constexpr u64 DefaultNormalTextureKey = HashName("DefaultNormalTexture");

// The compute shader that draws the thumbnails of image array stats, which a game that
// shows them cooks from the Rocket mount.
constexpr u64 StatThumbnailShaderKey = HashName("Rocket/Shaders/StatThumbnail.comp.shader");

Task<bool> CreateModel(u64 key, Mesh mesh);
void UnloadModel(u64 key);
const Model* FindModel(u64 key);

// The fonts of loaded font assets, under the IDs of their assets.
const Font* FindFont(u64 key);

u64 GetIndexPoolAddress();
u64 GetVertexPoolAddress();

// Marks a function of the C bridge as exported from the executable, so that the FFI of
// a script or the editor finds it by name.
#ifndef GRAPHICS_API
#if defined(_WIN32)
#define GRAPHICS_API __declspec(dllexport)
#else
#define GRAPHICS_API __attribute__((visibility("default")))
#endif
#endif

// The C bridge of the graphics module, the functions the editor calls to read back what
// the frames render. They are defined in Graphics.cpp and called on the thread that runs
// the frames. A request is taken at the end of the next frame, after every pass, and its
// pixels arrive CONCURRENT_FRAME_COUNT frames later, so a caller polls for a newer frame.
extern "C"
{
    GRAPHICS_API void Graphics_SetBackBufferExtent(uint32_t width, uint32_t height);

    GRAPHICS_API void Graphics_RequestBackBufferReadback();
    GRAPHICS_API void Graphics_RequestReadback(const char* texture_name);
    GRAPHICS_API bool Graphics_GetLatestReadbackInfo(uint32_t* width, uint32_t* height, uint32_t* format, uint64_t* frame);
    GRAPHICS_API bool Graphics_CopyLatestReadback(void* destination, uint64_t stride, uint64_t size);

    GRAPHICS_API MeshBuilder* Graphics_CreateMeshBuilder();
    GRAPHICS_API void Graphics_DestroyMeshBuilder(MeshBuilder* builder);
    GRAPHICS_API void Graphics_MeshBuilderAddTriangle(MeshBuilder* builder, const Vertex* a, const Vertex* b, const Vertex* c);
    GRAPHICS_API void Graphics_MeshBuilderAddQuad(MeshBuilder* builder, const Vertex* a, const Vertex* b, const Vertex* c, const Vertex* d);
    GRAPHICS_API void Graphics_MeshBuilderClear(MeshBuilder* builder);
    GRAPHICS_API uint64_t Graphics_MeshBuilderBuild(const MeshBuilder* builder, const char* name);

    GRAPHICS_API PrimitiveBuilder* Graphics_CreatePrimitiveBuilder();
    GRAPHICS_API void Graphics_DestroyPrimitiveBuilder(PrimitiveBuilder* builder);
    GRAPHICS_API void Graphics_PrimitiveBuilderSetColor(PrimitiveBuilder* builder, uint8_t r, uint8_t g, uint8_t b, uint8_t a);
    GRAPHICS_API void Graphics_PrimitiveBuilderSetExtent(PrimitiveBuilder* builder, float x, float y, float z);
    GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildTriangle(const PrimitiveBuilder* builder, const char* name);
    GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildQuad(const PrimitiveBuilder* builder, const char* name);
    GRAPHICS_API uint64_t Graphics_PrimitiveBuilderBuildBox(const PrimitiveBuilder* builder, const char* name);
}
