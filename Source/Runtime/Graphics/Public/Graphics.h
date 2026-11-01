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
