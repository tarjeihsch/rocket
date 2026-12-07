#include "GraphicsUtils.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>

#include <Application.h>
#include <Asset.h>
#include <Assertion.h>
#include <Jobs/JobResume.h>
#include <Jobs/JobSystem.h>
#include <Log.h>
#include <Math/MathUtils.h>

#include "Graphics.h"
#include "GraphicsGlobals.h"

static_assert(sizeof(ShaderBufferReference) == 8);
static_assert(sizeof(ShaderTextureReference) == 8);
static_assert(sizeof(Vertex) == 60);

namespace
{
    DECLARE_COUNTER_STAT(DrawCalls, "Draw Calls", GPU);
    DECLARE_COUNTER_STAT(BatchDrawCalls, "Batch Draw Calls", GPU);
    DECLARE_COUNTER_STAT(Instances, "Instances", GPU);
    DECLARE_COUNTER_STAT(Vertices, "Vertices", GPU);
    DECLARE_COUNTER_STAT(Triangles, "Triangles", GPU);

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

    GPUPtr<RHI::GPUGraphicsPipeline> BuildGraphicsPipeline(const GraphicsPipelineKey& key, const RHI::GPUShader& vertex_shader, const RHI::GPUShader& fragment_shader)
    {
        RHI::GPUGraphicsPipelineDesc desc;
        desc.vertex_shader = &vertex_shader;
        desc.fragment_shader = &fragment_shader;
        desc.topology = key.line_list ? RHI::GPUPrimitiveTopology::LineList : RHI::GPUPrimitiveTopology::TriangleList;
        desc.polygon_mode = key.line_list || key.wireframe ? RHI::GPUPolygonMode::Line : RHI::GPUPolygonMode::Fill;
        desc.cull_mode = key.cull;
        desc.front_face = RHI::GPUFrontFace::Clockwise;
        std::memcpy(desc.color_formats, key.color_formats, sizeof(desc.color_formats));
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

        return GPUPtr<RHI::GPUGraphicsPipeline>(RHI::GetRHI()->CreateGraphicsPipeline(desc));
    }

    bool SameDesc(const RHI::GPUTextureDesc& left, const RHI::GPUTextureDesc& right)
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

    bool SameDesc(const RHI::GPUBufferDesc& left, const RHI::GPUBufferDesc& right)
    {
        return left.size == right.size && left.heap_type == right.heap_type && left.flags == right.flags;
    }

    TextureHandle AddNode(RenderGraphState& state, std::string_view name, RHI::GPUTexture* image, Texture2D* texture, GraphTexture* owned, RHI::GPUTextureLayout initial, RHI::GPUTextureLayout final)
    {
        for (u32 index = 0; index < state.textures.size(); ++index)
        {
            if (state.textures[index].image == image)
            {
                return { index };
            }
        }

        TextureNode& node = state.textures.emplace_back();
        node.name = name;
        node.image = image;
        node.texture = texture;
        node.owned = owned;
        node.initial_layout = initial;
        node.final_layout = final;
        node.layout = initial;

        return { static_cast<u32>(state.textures.size() - 1) };
    }

    BufferHandle AddNode(RenderGraphState& state, std::string_view name, RHI::GPUBuffer* buffer, GraphBuffer* owned, RHI::GPUAccessType initial, RHI::GPUAccessType final)
    {
        for (u32 index = 0; index < state.buffers.size(); ++index)
        {
            if (state.buffers[index].buffer == buffer)
            {
                return { index };
            }
        }

        BufferNode& node = state.buffers.emplace_back();
        node.name = name;
        node.buffer = buffer;
        node.owned = owned;
        node.initial_access = initial;
        node.final_access = final;
        node.access = initial;

        return { static_cast<u32>(state.buffers.size() - 1) };
    }

    PassRecord& AddPass(RenderGraphState& state, PassType type, const PassInfo& info, std::span<const TextureUse> textures, std::span<const BufferUse> buffers, PassCallback callback)
    {
        PassRecord& pass = state.passes.emplace_back();
        pass.type = type;
        pass.name = info.name;
        pass.side_effect = info.side_effect;
        pass.textures.assign(textures.begin(), textures.end());
        pass.buffers.assign(buffers.begin(), buffers.end());
        pass.callback = std::move(callback);

        return pass;
    }

    DECLARE_COUNTER_STAT(RenderPasses, "Render Passes", GPU);
    DECLARE_COUNTER_STAT(ComputePasses, "Compute Passes", GPU);
    DECLARE_COUNTER_STAT(CopyPasses, "Copy Passes", GPU);
    DECLARE_COUNTER_STAT(CulledPasses, "Culled Passes", GPU);

    // A read after a read of the same layout needs no barrier.
    bool NeedsBarrier(bool same_state, ResourceUsage last_usage, ResourceUsage usage)
    {
        return !same_state || usage != ResourceUsage::Read || last_usage != ResourceUsage::Read;
    }

    // Marks the passes that write what a later live pass reads, or an import, or have a side
    // effect, and those they depend on.
    std::vector<bool> CullPasses(RenderGraphState& state)
    {
        const u32 pass_count = static_cast<u32>(state.passes.size());

        std::vector<u32> texture_writers(state.textures.size(), InvalidResourceIndex);
        std::vector<u32> buffer_writers(state.buffers.size(), InvalidResourceIndex);
        std::vector<bool> live(pass_count, false);

        const auto use = [&](u32 pass_index, u32& writer, ResourceUsage usage, bool imported)
        {
            PassRecord& pass = state.passes[pass_index];

            if (usage != ResourceUsage::Write && writer != InvalidResourceIndex)
            {
                pass.dependencies.push_back(writer);
            }

            if (usage != ResourceUsage::Read)
            {
                writer = pass_index;
                live[pass_index] = live[pass_index] || imported;
            }
        };

        for (u32 pass_index = 0; pass_index < pass_count; ++pass_index)
        {
            PassRecord& pass = state.passes[pass_index];
            live[pass_index] = pass.side_effect;

            for (const TextureUse& texture : pass.textures)
            {
                use(pass_index, texture_writers[texture.texture.index], texture.usage, state.textures[texture.texture.index].owned == nullptr);
            }

            for (const BufferUse& buffer : pass.buffers)
            {
                use(pass_index, buffer_writers[buffer.buffer.index], buffer.usage, state.buffers[buffer.buffer.index].owned == nullptr);
            }
        }

        for (u32 pass_index = pass_count; pass_index > 0; --pass_index)
        {
            if (live[pass_index - 1])
            {
                for (const u32 dependency : state.passes[pass_index - 1].dependencies)
                {
                    live[dependency] = true;
                }
            }
        }

        return live;
    }

    void BeginRenderPass(RHI::GPUCommandList& command_list, RenderGraphState& state, PassRecord& pass)
    {
        const RenderPassDesc& desc = pass.render;

        std::array<RHI::GPUColorAttachment, RHI::MAX_COLOR_ATTACHMENT_COUNT> colors = {};
        RHI::GPUDepthAttachment depth = {};

        RHI::GPURenderPass render_pass = {};
        render_pass.color_attachment_count = desc.color_attachment_count;
        render_pass.render_width = desc.width;
        render_pass.render_height = desc.height;

        for (u32 index = 0; index < desc.color_attachment_count; ++index)
        {
            const ColorAttachment& attachment = desc.color_attachments[index];
            colors[index] = { state.textures[attachment.texture.index].image, attachment.clear_value, attachment.load_op, attachment.store_op };
            render_pass.color_attachments[index] = &colors[index];
        }

        if (desc.depth_attachment.texture.IsValid())
        {
            const DepthAttachment& attachment = desc.depth_attachment;
            depth.texture = state.textures[attachment.texture.index].image;
            depth.clear_value = attachment.clear_value;
            depth.load_op = attachment.load_op;
            depth.store_op = attachment.store_op;
            render_pass.depth_attachment = &depth;
        }

        command_list.BeginRenderPass(&render_pass);
        command_list.SetViewport(0.0f, static_cast<float>(desc.height), static_cast<float>(desc.width), -static_cast<float>(desc.height), 0.0f, 1.0f);
        command_list.SetScissor(0, 0, desc.width, desc.height);

        pass.bound_scissor = Vector4i(0, 0, static_cast<i32>(desc.width), static_cast<i32>(desc.height));
    }

}

bool TextureHandle::IsValid() const
{
    return index != InvalidResourceIndex;
}

bool BufferHandle::IsValid() const
{
    return index != InvalidResourceIndex;
}

bool GraphicsPipelineHandle::IsValid() const
{
    return index != InvalidResourceIndex;
}

bool ComputePipelineHandle::IsValid() const
{
    return index != InvalidResourceIndex;
}

ShaderBufferReference ShaderBufferReference::Offset(u64 bytes) const
{
    return { address + bytes };
}

bool Mesh::IsResident() const
{
    return allocation.vertices.IsValid();
}

void DeferredReleaseQueue::Add(u64 frame, Release release)
{
    ensure(releases.empty() || frame >= releases.back().frame, "A deferred release in frame %llu after one in frame %llu",
        static_cast<unsigned long long>(frame), static_cast<unsigned long long>(releases.back().frame));

    releases.push_back({ frame, std::move(release) });
}

void DeferredReleaseQueue::RunUntil(u64 frame)
{
    // Each is taken out before it runs, so one that adds another leaves the queue whole.
    while (!releases.empty() && releases.front().frame <= frame)
    {
        Release release = std::move(releases.front().release);
        releases.pop_front();
        release();
    }
}

void DeferredReleaseQueue::RunAll()
{
    RunUntil(~0ull);
}

SlotAllocator::SlotAllocator(u32 begin, u32 count, u32 stride)
    : begin(begin)
    , stride(stride)
    , taken(count / stride, false)
{
    free.reserve(count / stride);

    for (u32 index = count / stride; index > 0; --index)
    {
        free.push_back(begin + (index - 1) * stride);
    }
}

u32 SlotAllocator::Allocate()
{
    if (free.empty())
    {
        return InvalidResourceIndex;
    }

    const u32 slot = free.back();
    free.pop_back();
    taken[(slot - begin) / stride] = true;

    return slot;
}

void SlotAllocator::Release(u32 slot)
{
    const u32 index = (slot - begin) / stride;

    ensure(slot >= begin && index < taken.size() && taken[index], "Slot %u is not taken", slot);

    taken[index] = false;
    free.push_back(slot);
}

FrameAllocator::~FrameAllocator()
{
    Reset();
}

void FrameAllocator::Initialize(u64 capacity, RHI::GPUMemoryPool* pool)
{
    ensure(buffer == nullptr && capacity > 0 && capacity % 16 == 0);

    // Draws read their indirect arguments from the frame's slice too.
    RHI::GPUBufferDesc desc = RHI::GPUBufferDesc::UploadBuffer(capacity * RHI::CONCURRENT_FRAME_COUNT, RHI::GPUBufferFlag::Storage | RHI::GPUBufferFlag::Indirect);
    desc.pool = pool;

    buffer.reset(RHI::GetRHI()->CreateBuffer(desc));
    buffer->SetDebugName("Frame Upload");
    mapped = static_cast<u8*>(buffer->Lock());
    frame_capacity = capacity;
}

void FrameAllocator::Reset()
{
    if (mapped != nullptr)
    {
        buffer->Unlock();
    }

    buffer.reset();
    mapped = nullptr;
    frame_capacity = 0;
    slice_start = 0;
    offset = 0;
}

void FrameAllocator::BeginFrame(u32 slot)
{
    slice_start = static_cast<u64>(slot) * frame_capacity;
    offset = 0;
}

FrameAllocator::Allocation FrameAllocator::Allocate(u64 size, u64 alignment)
{
    const u64 start = (offset + alignment - 1) & ~(alignment - 1);

    if (mapped == nullptr || start + size > frame_capacity)
    {
        Log::Error("[Graphics] The frame upload of %llu bytes does not fit\n", static_cast<unsigned long long>(size));
        return {};
    }

    offset = start + size;

    const u64 buffer_offset = slice_start + start;
    return { mapped + buffer_offset, buffer_offset, { buffer->GetVirtualAddress() + buffer_offset } };
}

ShaderBufferReference FrameAllocator::Upload(const void* data, u64 size, u64 alignment)
{
    const Allocation allocation = Allocate(size, alignment);

    if (allocation.data == nullptr)
    {
        return {};
    }

    std::memcpy(allocation.data, data, size);
    return allocation.reference;
}

BufferPoolBase::~BufferPoolBase()
{
    Reset();
}

void BufferPoolBase::Initialize(u64 item_stride, u64 capacity, const RHI::GPUBufferDesc& buffer_desc, std::string_view debug_name, BufferPoolMemory pool_memory)
{
    ensure(buffer == nullptr && item_stride > 0 && capacity > 0);

    stride = item_stride;
    memory = pool_memory;
    zeroed = 0;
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

    Reclaim();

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
    if (!block.IsValid())
    {
        return;
    }

    if (IsFrameFinished(RHI::GetFrameCounter()))
    {
        blocks.Free(block);
        return;
    }

    // A call between two frames is counted with the next one, which is later than it has to be,
    // never earlier.
    retired.push_back({ RHI::GetFrameCounter(), block });
}

void BufferPoolBase::Reclaim()
{
    while (!retired.empty() && IsFrameFinished(retired.front().frame))
    {
        blocks.Free(retired.front().block);
        retired.pop_front();
    }
}

void BufferPoolBase::QueueWrite(const BlockAllocator::Block& block, u64 first, std::span<const u8> bytes)
{
    ensure(block.IsValid() && bytes.size() % stride == 0 && first + bytes.size() / stride <= block.size, "A write of %llu bytes past a block of %s",
        static_cast<unsigned long long>(bytes.size()), name.c_str());
    ensure(bytes.size() <= GRAPHICS_POOL_WRITE_FRAME_BUDGET, "A write of %llu bytes into %s is larger than a frame makes",
        static_cast<unsigned long long>(bytes.size()), name.c_str());

    if (!bytes.empty())
    {
        pending.push_back({ (block.offset + first) * stride, std::vector<u8>(bytes.begin(), bytes.end()) });
    }
}

void BufferPoolBase::Reset()
{
    buffer.reset();
    blocks = BlockAllocator();
    desc = RHI::GPUBufferDesc();
    name.clear();
    stride = 0;
    memory = BufferPoolMemory::Undefined;
    zeroed = 0;
    pending.clear();
    retired.clear();
}

// The GPU is idle first, so nothing reads or writes the buffer meanwhile. The queued writes keep
// their offsets, which the larger buffer has too.
void BufferPoolBase::Grow(u64 count)
{
    const u64 capacity = blocks.GetCapacity();
    const u64 grown_capacity = (std::max)(capacity + capacity / 2, capacity + count);

    RHI::GetRHI()->WaitIdle();

    RHI::GPUBufferDesc grown_desc = desc;
    grown_desc.size = grown_capacity * stride;

    GPUPtr<RHI::GPUBuffer> grown(RHI::GetRHI()->CreateBuffer(grown_desc));
    grown->SetDebugName(name.c_str());

    std::unique_ptr<RHI::GPUCommandList> command_list(RHI::GetRHI()->CreateCommandList({ RHI::GPUQueueFlag::Graphics }));
    command_list->Begin();
    command_list->CopyBufferToBuffer(buffer.get(), grown.get(), capacity * stride, 0, 0);
    command_list->End();
    RHI::GetRHI()->SubmitImmediate(command_list.get());

    buffer = std::move(grown);
    desc = grown_desc;
    blocks.Grow(grown_capacity);

    Log::Printf("[Graphics] %s grew from %llu to %llu\n", name.c_str(), static_cast<unsigned long long>(capacity), static_cast<unsigned long long>(grown_capacity));
}

size_t PipelineCache::KeyHash::operator()(const GraphicsPipelineKey& key) const
{
    size_t hash = static_cast<size_t>(key.vertex_shader);
    hash = hash * 31u + static_cast<size_t>(key.fragment_shader);
    hash = hash * 31u + static_cast<size_t>(key.cull);
    hash = hash * 31u + static_cast<size_t>(key.compare_op);
    hash = hash * 31u + static_cast<size_t>(key.blend);
    hash = hash * 31u + (key.depth_test ? 1u : 0u);
    hash = hash * 31u + (key.depth_write ? 1u : 0u);
    hash = hash * 31u + (key.wireframe ? 1u : 0u);
    hash = hash * 31u + (key.line_list ? 1u : 0u);

    for (u32 index = 0; index < key.color_format_count; ++index)
    {
        hash = hash * 31u + static_cast<size_t>(key.color_formats[index]);
    }

    return hash * 31u + static_cast<size_t>(key.depth_format);
}

GraphicsPipelineHandle PipelineCache::GetGraphics(const GraphicsPipelineKey& key)
{
    const auto [entry, inserted] = graphics_lookup.try_emplace(key, static_cast<u32>(graphics.size()));

    if (inserted)
    {
        graphics.push_back({ key });
    }

    return { entry->second };
}

ComputePipelineHandle PipelineCache::GetCompute(u64 compute_shader)
{
    const auto [entry, inserted] = compute_lookup.try_emplace(compute_shader, static_cast<u32>(compute.size()));

    if (inserted)
    {
        compute.push_back({ compute_shader });
    }

    return { entry->second };
}

// A stale entry is built once its shaders are loaded. One that fails to build stays empty until
// a shader of it reloads.
const RHI::GPUGraphicsPipeline* PipelineCache::Resolve(GraphicsPipelineHandle handle)
{
    if (!handle.IsValid())
    {
        return nullptr;
    }

    GraphicsEntry& entry = graphics[handle.index];

    if (entry.stale && HasShader(entry.key.vertex_shader) && HasShader(entry.key.fragment_shader))
    {
        entry.pipeline = BuildGraphicsPipeline(entry.key, *shaders.at(entry.key.vertex_shader), *shaders.at(entry.key.fragment_shader));
        entry.stale = false;

        if (entry.pipeline == nullptr)
        {
            Log::Error("[Graphics] Failed to build a graphics pipeline\n");
        }
    }

    return entry.pipeline.get();
}

const RHI::GPUComputePipeline* PipelineCache::Resolve(ComputePipelineHandle handle)
{
    if (!handle.IsValid())
    {
        return nullptr;
    }

    ComputeEntry& entry = compute[handle.index];

    if (entry.stale && HasShader(entry.shader))
    {
        RHI::GPUComputePipelineDesc desc;
        desc.computeShader = shaders.at(entry.shader).get();

        entry.pipeline.reset(RHI::GetRHI()->CreateComputePipeline(desc));
        entry.stale = false;

        if (entry.pipeline == nullptr)
        {
            Log::Error("[Graphics] Failed to build a compute pipeline\n");
        }
    }

    return entry.pipeline.get();
}

bool PipelineCache::AddShader(u64 id, const Shader& shader)
{
    RHI::GPUShaderDesc desc;
    desc.bytecode = shader.bytecode.data();
    desc.bytecode_size = shader.bytecode.size();
    desc.stage_flag = GetShaderStageFlag(shader.stage);

    GPUPtr<RHI::GPUShader> created(RHI::GetRHI()->CreateShader(desc));

    if (created == nullptr)
    {
        return false;
    }

    RemoveShader(id);
    shaders.emplace(id, std::move(created));

    return true;
}

void PipelineCache::RemoveShader(u64 id)
{
    const auto shader = shaders.find(id);

    if (shader == shaders.end())
    {
        return;
    }

    for (GraphicsEntry& entry : graphics)
    {
        if (entry.key.vertex_shader == id || entry.key.fragment_shader == id)
        {
            entry.pipeline.reset();
            entry.stale = true;
        }
    }

    for (ComputeEntry& entry : compute)
    {
        if (entry.shader == id)
        {
            entry.pipeline.reset();
            entry.stale = true;
        }
    }

    shaders.erase(shader);
}

void PipelineCache::Clear()
{
    graphics.clear();
    graphics_lookup.clear();
    compute.clear();
    compute_lookup.clear();
    shaders.clear();
}

PassContext::PassContext(RenderGraph& graph, PassRecord& pass)
    : graph(graph)
    , pass(pass)
{
}

ShaderBufferReference PassContext::GetReference(BufferHandle buffer, u64 offset) const
{
    return { graph.state->buffers[buffer.index].buffer->GetVirtualAddress() + offset };
}

const Texture2D& PassContext::GetTexture(TextureHandle texture) const
{
    const TextureNode& node = graph.state->textures[texture.index];
    ensure(node.texture != nullptr, "%s is an image without bindless slots", node.name.c_str());

    return *node.texture;
}

void PassContext::Draw(const DrawCommand& command, const PushData& push)
{
    ensure(pass.type == PassType::Render, "%s draws, which only a render pass does", pass.name.c_str());

    const RHI::GPUGraphicsPipeline* pipeline = graph.state->pipelines->Resolve(command.pipeline);

    if (pipeline == nullptr)
    {
        return;
    }

    const auto declared = [this](BufferHandle buffer)
    {
        return std::ranges::any_of(pass.buffers, [buffer](const BufferUse& use)
        {
            return use.buffer == buffer;
        });
    };

    ensure(!command.index_buffer.IsValid() || declared(command.index_buffer), "A draw's index buffer is one its pass declares");
    ensure(!command.indirect_buffer.IsValid() || (declared(command.indirect_buffer) && declared(command.count_buffer) && command.index_buffer.IsValid()), "An indirect draw is indexed, and its pass declares its buffers");

    RHI::GPUCommandList& command_list = *pass.command_list;
    RenderGraphState& state = *graph.state;

    if (pipeline != pass.bound_pipeline)
    {
        command_list.SetGraphicsPipeline(pipeline);
        pass.bound_pipeline = pipeline;
    }

    const Vector4i scissor = command.scissor.z > 0 ? command.scissor : Vector4i(0, 0, static_cast<i32>(pass.render.width), static_cast<i32>(pass.render.height));

    if (scissor.x != pass.bound_scissor.x || scissor.y != pass.bound_scissor.y || scissor.z != pass.bound_scissor.z || scissor.w != pass.bound_scissor.w)
    {
        command_list.SetScissor(scissor.x, scissor.y, static_cast<u32>(scissor.z), static_cast<u32>(scissor.w));
        pass.bound_scissor = scissor;
    }

    const std::span<const ShaderBufferReference> references = push.Get();

    if (!references.empty())
    {
        command_list.SetPushConstants(references.data(), static_cast<u32>(references.size_bytes()));
    }

    const RHI::GPUBuffer* index_buffer = command.index_buffer.IsValid() ? state.buffers[command.index_buffer.index].buffer : nullptr;

    if (index_buffer != nullptr && index_buffer != pass.bound_index_buffer)
    {
        command_list.SetIndexBuffer(index_buffer, 0);
        pass.bound_index_buffer = index_buffer;
    }

    if (command.indirect_buffer.IsValid())
    {
        // The GPU sizes indirect draws, so only their call is counted.
        ADD_COUNTER_STAT(BatchDrawCalls, 1);

        command_list.DrawIndexedIndirectCount(
            state.buffers[command.indirect_buffer.index].buffer,
            command.indirect_offset,
            state.buffers[command.count_buffer.index].buffer,
            command.count_offset,
            command.max_draw_count);

        return;
    }

    const u32 vertex_count = index_buffer != nullptr ? command.index_count : command.vertex_count;

    ADD_COUNTER_STAT(DrawCalls, 1);
    ADD_COUNTER_STAT(Instances, static_cast<i32>(command.instance_count));
    ADD_COUNTER_STAT(Vertices, static_cast<i32>(vertex_count * command.instance_count));
    ADD_COUNTER_STAT(Triangles, static_cast<i32>(vertex_count / 3 * command.instance_count));

    if (index_buffer != nullptr)
    {
        command_list.DrawIndexed(command.index_count, command.instance_count, command.first_index, command.vertex_offset, command.first_instance);
    }
    else
    {
        command_list.Draw(command.vertex_count, command.instance_count, command.first_vertex, command.first_instance);
    }
}

void PassContext::Dispatch(const DispatchCommand& command, const PushData& push)
{
    ensure(pass.type == PassType::Compute, "%s dispatches, which only a compute pass does", pass.name.c_str());

    const RHI::GPUComputePipeline* pipeline = graph.state->pipelines->Resolve(command.pipeline);

    if (pipeline == nullptr)
    {
        return;
    }

    RHI::GPUCommandList& command_list = *pass.command_list;
    command_list.SetComputePipeline(pipeline);

    const std::span<const ShaderBufferReference> references = push.Get();

    if (!references.empty())
    {
        command_list.SetPushConstants(references.data(), static_cast<u32>(references.size_bytes()));
    }

    command_list.Dispatch(command.group_count_x, command.group_count_y, command.group_count_z);
}

void PassContext::FillBuffer(BufferHandle buffer, u64 offset, u64 size, u32 value)
{
    ensure(pass.type != PassType::Render && (offset & 3) == 0 && (size & 3) == 0);

    pass.command_list->FillBuffer(graph.state->buffers[buffer.index].buffer, size, offset, value);
}

void PassContext::CopyBuffer(BufferHandle source, BufferHandle target, u64 size, u64 source_offset, u64 target_offset)
{
    ensure(pass.type != PassType::Render);

    pass.command_list->CopyBufferToBuffer(graph.state->buffers[source.index].buffer, graph.state->buffers[target.index].buffer, size, source_offset, target_offset);
}

RenderGraph::RenderGraph()
    : state(std::make_unique<RenderGraphState>())
{
}

RenderGraph::~RenderGraph() = default;

void RenderGraph::Initialize(RHI::GPUMemoryPool* pool, FrameAllocator& upload, PipelineCache& pipelines)
{
    state->pool = pool;
    state->upload = &upload;
    state->pipelines = &pipelines;
}

TextureHandle RenderGraph::CreateTexture(std::string_view name, const RHI::GPUTextureDesc& desc, SamplerType sampler)
{
    auto entry = state->owned_textures.find(name);

    if (entry == state->owned_textures.end())
    {
        entry = state->owned_textures.emplace(std::string(name), std::make_unique<GraphTexture>()).first;
    }

    GraphTexture& owned = *entry->second;

    if (owned.texture.image == nullptr || !SameDesc(owned.desc, desc) || owned.sampler != sampler)
    {
        owned.texture = {};

        RHI::GPUTextureDesc pooled = desc;
        pooled.pool = state->pool;

        Texture2D texture;
        texture.image.reset(RHI::GetRHI()->CreateTexture(pooled));
        texture.image->SetDebugName(entry->first.c_str());

        if (!RegisterTexture(texture, sampler, (desc.flags & RHI::GPUTextureFlag::UAV) != 0))
        {
            return {};
        }

        owned.texture = std::move(texture);
        owned.desc = desc;
        owned.sampler = sampler;
        owned.layout = RHI::GPUTextureLayout::Undefined;
    }

    return AddNode(*state, name, owned.texture.image.get(), &owned.texture, &owned, owned.layout, owned.layout);
}

BufferHandle RenderGraph::CreateBuffer(std::string_view name, const RHI::GPUBufferDesc& desc)
{
    auto entry = state->owned_buffers.find(name);

    if (entry == state->owned_buffers.end())
    {
        entry = state->owned_buffers.emplace(std::string(name), std::make_unique<GraphBuffer>()).first;
    }

    GraphBuffer& owned = *entry->second;

    if (owned.buffer == nullptr || !SameDesc(owned.desc, desc))
    {
        RHI::GPUBufferDesc pooled = desc;
        pooled.pool = state->pool;

        owned.buffer.reset(RHI::GetRHI()->CreateBuffer(pooled));
        owned.buffer->SetDebugName(entry->first.c_str());
        owned.desc = desc;
        owned.access = RHI::GPUAccessType::Undefined;
    }

    return AddNode(*state, name, owned.buffer.get(), &owned, owned.access, owned.access);
}

TextureHandle RenderGraph::ImportTexture(std::string_view name, Texture2D& texture, RHI::GPUTextureLayout initial_layout, RHI::GPUTextureLayout final_layout)
{
    return AddNode(*state, name, texture.image.get(), &texture, nullptr, initial_layout, final_layout);
}

TextureHandle RenderGraph::ImportTexture(std::string_view name, RHI::GPUTexture& image, RHI::GPUTextureLayout initial_layout, RHI::GPUTextureLayout final_layout)
{
    return AddNode(*state, name, &image, nullptr, nullptr, initial_layout, final_layout);
}

BufferHandle RenderGraph::ImportBuffer(std::string_view name, RHI::GPUBuffer& buffer, RHI::GPUAccessType initial_access, RHI::GPUAccessType final_access)
{
    return AddNode(*state, name, &buffer, nullptr, initial_access, final_access);
}

BufferHandle RenderGraph::ImportBuffer(std::string_view name, BufferPoolBase& pool, RHI::GPUAccessType initial_access, RHI::GPUAccessType final_access)
{
    const BufferHandle handle = ImportBuffer(name, *pool.buffer, initial_access, final_access);
    const BufferUse use = { handle, RHI::GPUAccessType::TransferDst, ResourceUsage::Write };
    const u64 capacity = pool.GetCapacity();

    if (pool.memory == BufferPoolMemory::Zeroed && capacity > pool.zeroed)
    {
        const u64 offset = pool.zeroed * pool.stride;
        const u64 size = (capacity - pool.zeroed) * pool.stride;

        AddCopyPass({ { "ZeroBufferPool", true }, {}, { &use, 1 } }, [handle, offset, size](PassContext& context)
        {
            context.FillBuffer(handle, offset, size, 0);
        });

        pool.zeroed = capacity;
    }

    struct Copy
    {
        u64 source;
        u64 target;
        u64 size;
    };

    std::vector<Copy> copies;

    while (!pool.pending.empty() && state->pool_write_bytes + pool.pending.front().bytes.size() <= GRAPHICS_POOL_WRITE_FRAME_BUDGET)
    {
        const BufferPoolBase::PendingWrite& write = pool.pending.front();
        const FrameAllocator::Allocation allocation = state->upload->Allocate(write.bytes.size());

        if (allocation.data == nullptr)
        {
            break;
        }

        std::memcpy(allocation.data, write.bytes.data(), write.bytes.size());
        copies.push_back({ allocation.offset, write.offset, write.bytes.size() });
        state->pool_write_bytes += write.bytes.size();
        pool.pending.pop_front();
    }

    if (!copies.empty())
    {
        // Taken out of the queue, so they are made even when nothing reads the buffer this frame.
        AddCopyPass({ { "BufferPoolWrites", true }, {}, { &use, 1 } }, [this, handle, source = state->upload->GetBuffer(), copies = std::move(copies)](PassContext& context)
        {
            RHI::GPUBuffer* target = state->buffers[handle.index].buffer;

            for (const Copy& copy : copies)
            {
                GetPassCommandList(context).CopyBufferToBuffer(source, target, copy.size, copy.source, copy.target);
            }
        });
    }

    return handle;
}

void RenderGraph::AddRenderPass(const RenderPassDesc& desc, PassCallback callback)
{
    PassRecord& pass = AddPass(*state, PassType::Render, desc.info, desc.textures, desc.buffers, std::move(callback));
    pass.render = desc;
    pass.render.textures = {};
    pass.render.buffers = {};

    const auto usage = [](RHI::GPULoadOp load_op)
    {
        return load_op == RHI::GPULoadOp::Load ? ResourceUsage::ReadWrite : ResourceUsage::Write;
    };

    for (u32 index = 0; index < desc.color_attachment_count; ++index)
    {
        const ColorAttachment& attachment = desc.color_attachments[index];
        pass.textures.push_back({ attachment.texture, RHI::GPUTextureLayout::ColorAttachment, usage(attachment.load_op) });
    }

    if (desc.depth_attachment.texture.IsValid())
    {
        pass.textures.push_back({ desc.depth_attachment.texture, RHI::GPUTextureLayout::DepthAttachment, usage(desc.depth_attachment.load_op) });
    }
}

void RenderGraph::AddComputePass(const PassDesc& desc, PassCallback callback)
{
    AddPass(*state, PassType::Compute, desc.info, desc.textures, desc.buffers, std::move(callback));
}

void RenderGraph::AddCopyPass(const PassDesc& desc, PassCallback callback)
{
    AddPass(*state, PassType::Copy, desc.info, desc.textures, desc.buffers, std::move(callback));
}

void RenderGraph::AddFullscreenPass(const FullscreenPassDesc& desc, FullscreenPassCallback callback)
{
    GraphicsPipelineKey key;
    key.vertex_shader = FullscreenVertexShaderKey;
    key.fragment_shader = desc.fragment_shader;
    key.cull = RHI::GPUCullMode::None;
    key.blend = desc.blend;
    key.depth_test = false;
    key.depth_write = false;
    key.color_formats[0] = desc.target_format;

    const GraphicsPipelineHandle pipeline = Graphics::GetGraphicsPipeline(key);

    RenderPassDesc pass;
    pass.info = desc.info;
    pass.width = desc.width;
    pass.height = desc.height;
    pass.color_attachments[0] = { desc.target, desc.load_op, RHI::GPUStoreOp::Store };
    pass.color_attachment_count = 1;
    pass.textures = desc.textures;
    pass.buffers = desc.buffers;

    AddRenderPass(pass, [pipeline, callback = std::move(callback)](PassContext& context) mutable
    {
        // The callback runs either way, as it may read what the pass made.
        const PushData push = callback(context);

        DrawCommand command;
        command.pipeline = pipeline;
        command.vertex_count = 3;

        context.Draw(command, push);
    });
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
    slots = {};

    latest.clear();
    latest_frame = ~0ull;
}

void BufferReadback::Retire()
{
    Slot& slot = slots[RHI::GetCurrentFrame()];

    if (slot.size == 0 || !IsFrameFinished(slot.frame))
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
        slot.buffer->SetDebugName(name.c_str());
    }

    const BufferHandle target = graph.ImportBuffer(name, *slot.buffer, RHI::GPUAccessType::TransferDst, RHI::GPUAccessType::TransferDst);

    const BufferUse uses[] =
    {
        { source, RHI::GPUAccessType::TransferSrc, ResourceUsage::Read },
        { target, RHI::GPUAccessType::TransferDst, ResourceUsage::Write }
    };

    graph.AddCopyPass({ { name, true }, {}, uses }, [source, target, source_offset, target_offset = slot.size, size](PassContext& context)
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

TextureReadback::~TextureReadback()
{
    Reset();
}

void TextureReadback::Reset()
{
    slots = {};

    pixels.clear();
    latest = {};
    has_latest = false;
}

// Of the finished copies, only the newest is kept.
void TextureReadback::Retire()
{
    Slot* newest = nullptr;

    for (Slot& slot : slots)
    {
        if (slot.pending && IsFrameFinished(slot.image.frame) && (newest == nullptr || slot.image.frame > newest->image.frame))
        {
            newest = &slot;
        }
    }

    if (newest == nullptr || (has_latest && newest->image.frame <= latest.frame))
    {
        return;
    }

    const RHI::GPUTextureCopyFootprint& footprint = newest->footprint;
    pixels.resize(footprint.row_size * footprint.row_count);

    const u8* source = static_cast<const u8*>(newest->buffer->Lock());

    for (u32 row = 0; row < footprint.row_count; ++row)
    {
        std::memcpy(pixels.data() + row * footprint.row_size, source + row * footprint.row_pitch, footprint.row_size);
    }

    newest->buffer->Unlock();

    latest = newest->image;
    latest.pixels = pixels;
    has_latest = true;

    for (Slot& slot : slots)
    {
        slot.pending = slot.pending && slot.image.frame > latest.frame;
    }
}

bool TextureReadback::Request(RenderGraph& graph, TextureHandle texture, const RHI::GPUTextureDesc& desc)
{
    ensure(desc.flags & RHI::GPUTextureFlag::TransferSrc);

    Retire();

    Slot& slot = slots[RHI::GetCurrentFrame()];

    if (slot.pending)
    {
        return false;
    }

    slot.footprint = RHI::GetRHI()->GetTextureCopyFootprint(desc, 0, 0);

    // The GPU finished with the buffer of the slot when the frame acquired its back buffer.
    if (slot.buffer_size < slot.footprint.size)
    {
        slot.buffer.reset(RHI::GetRHI()->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(slot.footprint.size)));
        slot.buffer->SetDebugName("Texture Readback");
        slot.buffer_size = slot.footprint.size;
    }

    slot.image = { desc.width, desc.height, desc.format, RHI::GetFrameCounter(), {} };
    slot.pending = true;

    const BufferHandle buffer = graph.ImportBuffer("TextureReadback", *slot.buffer, RHI::GPUAccessType::TransferDst, RHI::GPUAccessType::TransferDst);
    const TextureUse texture_use{ texture, RHI::GPUTextureLayout::TransferSrc, ResourceUsage::Read };
    const BufferUse buffer_use{ buffer, RHI::GPUAccessType::TransferDst, ResourceUsage::Write };

    graph.AddCopyPass({ { "TextureReadback", true }, { &texture_use, 1 }, { &buffer_use, 1 } },
        [image = GetGraphImage(graph, texture), target = slot.buffer.get(), width = desc.width, height = desc.height](PassContext& context)
    {
        GetPassCommandList(context).CopyTextureToBuffer(image, width, height, 0, 0, target, 0);
    });

    return true;
}

bool TextureReadback::GetLatest(TextureReadbackImage& image)
{
    Retire();

    if (has_latest)
    {
        image = latest;
    }

    return has_latest;
}

static AABB ComputeAABB(const std::vector<Vertex>& vertices)
{
    if (vertices.empty())
    {
        return {};
    }

    AABB result = { vertices[0].position, vertices[0].position };

    for (const Vertex& vertex : vertices)
    {
        result.min = Vector3(Math::Min(result.min.x, vertex.position.x), Math::Min(result.min.y, vertex.position.y), Math::Min(result.min.z, vertex.position.z));
        result.max = Vector3(Math::Max(result.max.x, vertex.position.x), Math::Max(result.max.y, vertex.position.y), Math::Max(result.max.z, vertex.position.z));
    }

    return result;
}

MeshBuilder& MeshBuilder::AddTriangle(const Vertex& a, const Vertex& b, const Vertex& c)
{
    const u32 base = static_cast<u32>(mesh.vertices.size());

    mesh.vertices.push_back(a);
    mesh.vertices.push_back(b);
    mesh.vertices.push_back(c);

    mesh.faces.push_back(Face{ { base, base + 1, base + 2 } });

    return *this;
}

MeshBuilder& MeshBuilder::AddQuad(const Vertex& a, const Vertex& b, const Vertex& c, const Vertex& d)
{
    AddTriangle(a, b, c);
    AddTriangle(a, c, d);

    return *this;
}

Mesh MeshBuilder::Build() const
{
    Mesh result = mesh;
    result.aabb = ComputeAABB(result.vertices);
    result.submeshes = { Submesh{ 0, static_cast<u32>(result.faces.size() * 3), result.aabb, 0 } };
    result.material_slots = { MaterialSlot{ 0, 0 } };

    return result;
}

void MeshBuilder::Clear()
{
    mesh = {};
}

// UV u runs along a to b, and v along a to d.
static void AddFace(MeshBuilder& builder, const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d, const Vector3& normal, Color32 color)
{
    const Vector3 tangent = (b - a).Normalize();
    const float sign = normal.Cross(tangent).Dot(d - a) < 0.0f ? -1.0f : 1.0f;
    const Vector4 tangent_sign(tangent.x, tangent.y, tangent.z, sign);

    builder.AddQuad(
        { a, normal, color, Vector2(0.0f, 0.0f), Vector2(0.0f, 0.0f), tangent_sign },
        { b, normal, color, Vector2(1.0f, 0.0f), Vector2(1.0f, 0.0f), tangent_sign },
        { c, normal, color, Vector2(1.0f, 1.0f), Vector2(1.0f, 1.0f), tangent_sign },
        { d, normal, color, Vector2(0.0f, 1.0f), Vector2(0.0f, 1.0f), tangent_sign });
}

PrimitiveBuilder& PrimitiveBuilder::SetColor(Color32 color)
{
    this->color = color;
    return *this;
}

PrimitiveBuilder& PrimitiveBuilder::SetExtent(Vector3 extent)
{
    this->extent = extent;
    return *this;
}

Mesh PrimitiveBuilder::BuildTriangle() const
{
    const float half_x = extent.x * 0.5f;
    const float half_y = extent.y * 0.5f;

    const Vector3 normal(0.0f, 0.0f, 1.0f);
    const Vector4 tangent(1.0f, 0.0f, 0.0f, 1.0f);

    return MeshBuilder()
        .AddTriangle(
            { Vector3(-half_x, -half_y, 0.0f), normal, color, Vector2(0.0f, 0.0f), Vector2(0.0f, 0.0f), tangent },
            { Vector3( half_x, -half_y, 0.0f), normal, color, Vector2(1.0f, 0.0f), Vector2(1.0f, 0.0f), tangent },
            { Vector3( 0.0f,   half_y, 0.0f), normal, color, Vector2(0.5f, 1.0f), Vector2(0.5f, 1.0f), tangent })
        .Build();
}

Mesh PrimitiveBuilder::BuildQuad() const
{
    const float half_x = extent.x * 0.5f;
    const float half_y = extent.y * 0.5f;

    MeshBuilder builder;
    AddFace(builder,
        Vector3(-half_x, -half_y, 0.0f),
        Vector3( half_x, -half_y, 0.0f),
        Vector3( half_x,  half_y, 0.0f),
        Vector3(-half_x,  half_y, 0.0f),
        Vector3(0.0f, 0.0f, 1.0f),
        color);

    return builder.Build();
}

Mesh PrimitiveBuilder::BuildBox() const
{
    const float half_x = extent.x * 0.5f;
    const float half_y = extent.y * 0.5f;
    const float half_z = extent.z * 0.5f;

    const Vector3 c000(-half_x, -half_y, -half_z);
    const Vector3 c100( half_x, -half_y, -half_z);
    const Vector3 c110( half_x,  half_y, -half_z);
    const Vector3 c010(-half_x,  half_y, -half_z);
    const Vector3 c001(-half_x, -half_y,  half_z);
    const Vector3 c101( half_x, -half_y,  half_z);
    const Vector3 c111( half_x,  half_y,  half_z);
    const Vector3 c011(-half_x,  half_y,  half_z);

    const Vector3 px(1.0f, 0.0f, 0.0f);
    const Vector3 py(0.0f, 1.0f, 0.0f);
    const Vector3 pz(0.0f, 0.0f, 1.0f);

    const Vector3 nx(-1.0f, 0.0f, 0.0f);
    const Vector3 ny(0.0f, -1.0f, 0.0f);
    const Vector3 nz(0.0f, 0.0f, -1.0f);

    MeshBuilder builder;
    AddFace(builder, c001, c101, c111, c011, pz, color);
    AddFace(builder, c000, c010, c110, c100, nz, color);
    AddFace(builder, c100, c110, c111, c101, px, color);
    AddFace(builder, c000, c001, c011, c010, nx, color);
    AddFace(builder, c010, c011, c111, c110, py, color);
    AddFace(builder, c000, c100, c101, c001, ny, color);

    return builder.Build();
}

RHI::GPUPresentMode GetPresentMode(EVSyncMode mode)
{
    switch (mode)
    {
        case EVSyncMode::Off:      return RHI::GPUPresentMode::Immediate;
        case EVSyncMode::On:       return RHI::GPUPresentMode::FIFO;
        case EVSyncMode::Adaptive: return RHI::GPUPresentMode::FIFOAdaptive;
    }

    return RHI::GPUPresentMode::Immediate;
}

RHI::GPUCommandList& GetPassCommandList(PassContext& context)
{
    return *context.pass.command_list;
}

void ResetGraph(RenderGraph& graph)
{
    RenderGraphState& state = graph.GetState();
    state.textures.clear();
    state.buffers.clear();
    state.passes.clear();
    state.pool_write_bytes = 0;
}

void ExecuteGraph(RenderGraph& graph, RHI::GPUCommandList& command_list)
{
    RenderGraphState& state = graph.GetState();
    const std::vector<bool> live = CullPasses(state);

    std::vector<RHI::GPUTextureBarrier> texture_barriers;
    std::vector<RHI::GPUBufferBarrier> buffer_barriers;

    const auto submit_barriers = [&]
    {
        if (!texture_barriers.empty() || !buffer_barriers.empty())
        {
            command_list.Barrier(buffer_barriers.data(), static_cast<u32>(buffer_barriers.size()), texture_barriers.data(), static_cast<u32>(texture_barriers.size()));
        }

        texture_barriers.clear();
        buffer_barriers.clear();
    };

    for (u32 pass_index = 0; pass_index < state.passes.size(); ++pass_index)
    {
        if (!live[pass_index])
        {
            ADD_COUNTER_STAT(CulledPasses, 1);
            continue;
        }

        PassRecord& pass = state.passes[pass_index];
        pass.command_list = &command_list;

        switch (pass.type)
        {
            case PassType::Render:  ADD_COUNTER_STAT(RenderPasses, 1); break;
            case PassType::Compute: ADD_COUNTER_STAT(ComputePasses, 1); break;
            case PassType::Copy:    ADD_COUNTER_STAT(CopyPasses, 1); break;
        }

        const bool timed = StatGroup_GPU.IsEnabled();
        const u32 timing_begin = timed ? command_list.BeginTimelineQuery() : 0;

        command_list.BeginLabel(pass.name.c_str());

        for (const TextureUse& use : pass.textures)
        {
            TextureNode& node = state.textures[use.texture.index];

            if (NeedsBarrier(node.layout == use.layout, node.last_usage, use.usage))
            {
                texture_barriers.push_back({ node.image, node.layout, use.layout });
            }

            node.layout = use.layout;
            node.last_usage = use.usage;
        }

        for (const BufferUse& use : pass.buffers)
        {
            BufferNode& node = state.buffers[use.buffer.index];

            if (NeedsBarrier(node.access == use.access, node.last_usage, use.usage))
            {
                buffer_barriers.push_back({ node.buffer, node.access, use.access });
            }

            node.access = use.access;
            node.last_usage = use.usage;
        }

        submit_barriers();

        PassContext context(graph, pass);

        if (pass.type == PassType::Render)
        {
            BeginRenderPass(command_list, state, pass);
            pass.callback(context);
            command_list.EndRenderPass();
        }
        else
        {
            pass.callback(context);
        }

        command_list.EndLabel();

        if (timed)
        {
            GetFrameGPUTimings().push_back({ GetGPUStat(pass.name), timing_begin, command_list.EndTimelineQuery() });
        }
    }

    for (TextureNode& node : state.textures)
    {
        if (node.owned != nullptr)
        {
            node.owned->layout = node.layout;
        }
        else if (node.layout != node.final_layout)
        {
            texture_barriers.push_back({ node.image, node.layout, node.final_layout });
        }
    }

    for (BufferNode& node : state.buffers)
    {
        if (node.owned != nullptr)
        {
            node.owned->access = node.access;
        }
        else if (node.access != node.final_access)
        {
            buffer_barriers.push_back({ node.buffer, node.access, node.final_access });
        }
    }

    submit_barriers();
}

void DestroyGraphResources(RenderGraph& graph)
{
    RenderGraphState& state = graph.GetState();

    state.owned_textures.clear();
    state.owned_buffers.clear();
    ResetGraph(graph);
}

const TextureNode* FindGraphTexture(RenderGraph& graph, std::string_view name)
{
    for (const TextureNode& node : graph.GetState().textures)
    {
        if (node.owned != nullptr && node.name == name)
        {
            return &node;
        }
    }

    return nullptr;
}

TextureHandle GetGraphHandle(RenderGraph& graph, const TextureNode& node)
{
    return { static_cast<u32>(&node - graph.GetState().textures.data()) };
}

RHI::GPUTexture* GetGraphImage(RenderGraph& graph, TextureHandle texture)
{
    return graph.GetState().textures[texture.index].image;
}

