#pragma once

#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include <Delegate.h>
#include <Hash.h>

#include "GraphicsTypes.h"

struct RenderGraphState;
class RenderGraph;
class UploadBuffer;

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

    // Builds the top level acceleration structure of the models the instances name,
    // which have to be loaded, once a frame, and builds the bottom level structures
    // of the models loaded since. Only with RHI::GPUAdapter::raytracing_support.
    TopLevelAS BuildTopLevelAS(std::span<const TopLevelInstance> instances);

private:
    friend bool EndFrame();
    friend void RequestReadback(TextureHandle texture, const RHI::GPUTextureDesc& desc);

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

const GraphicsPipeline& GetPipeline(const PipelineKey& key);
const ComputePipeline& GetComputePipeline(std::string_view compute_shader);

// The textures of loaded bitmaps, under the IDs of their assets. A texture is only
// found once the GPU has it.
void UnloadTexture(u64 key);
const Texture2D* FindTexture(u64 key);

// The keys of the 1x1 textures a material map without a bitmap samples, which
// are loaded before any frame. White leaves the factor of the map as it is, and
// the normal is flat in tangent space.
constexpr u64 DefaultTextureKey = HashName("DefaultTexture");
constexpr u64 DefaultNormalTextureKey = HashName("DefaultNormalTexture");

// The models of loaded meshes, under the IDs of their assets, which draw from the
// geometry pools. A model is only found once the GPU has it.
void UnloadModel(u64 key);
const Model* FindModel(u64 key);

// The fonts of loaded font assets, under the IDs of their assets.
const Font* FindFont(u64 key);

u64 GetIndexPoolAddress();
u64 GetVertexPoolAddress();

class IModule* GetGraphicsModule();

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
    // Reads back the image the next frame presents, which the frame imports into its graph.
    GRAPHICS_API void Graphics_RequestBackBufferReadback();

    // Reads back the texture the graph of the next frame created under the name, which has
    // the TransferSrc flag. An imported texture has no description, and is not read back.
    GRAPHICS_API void Graphics_RequestReadback(const char* texture_name);

    // The size, the RHI::GPUFormat and the frame of the newest finished read-back, or false
    // when none has finished.
    GRAPHICS_API bool Graphics_GetLatestReadbackInfo(uint32_t* width, uint32_t* height, uint32_t* format, uint64_t* frame);

    // Copies the newest finished read-back into the destination of size bytes, a row every
    // stride bytes, or gives false when none has finished or it does not fit.
    GRAPHICS_API bool Graphics_CopyLatestReadback(void* destination, uint64_t stride, uint64_t size);
}
