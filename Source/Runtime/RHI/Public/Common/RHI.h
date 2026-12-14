#pragma once

#include "Common/RHITypes.h"

#include <Math/Vector.h>

enum class EVSyncMode : uint8_t;

namespace RHI
{
    struct GPUBuffer
    {
        virtual ~GPUBuffer() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
        virtual uint64_t GetVirtualAddress() const = 0;
        virtual uint64_t GetSize() const = 0;
        virtual void* Lock() = 0;
        virtual void Unlock() = 0;
    };

    struct GPUAccelerationStructure
    {
        virtual ~GPUAccelerationStructure() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
    };

    struct GPUAccelerationStructureBuilder
    {
        virtual ~GPUAccelerationStructureBuilder() = default;

        virtual void AddTriangles(const GPUAccelerationStructureTriangles& triangles) = 0;
        virtual void SetInstances(const GPUBuffer* instance_buffer, uint64_t offset, uint32_t count) = 0;
        virtual GPUAccelerationStructureSizes GetSizes() const = 0;
    };

    struct GPUTexture
    {
        virtual ~GPUTexture() = default;

        virtual void SetDebugName(const char* debug_name) = 0;

        virtual uint64_t GetSize() const = 0;
    };

    struct GPUSampler
    {
        virtual ~GPUSampler() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
    };

    struct GPUPipeline
    {
        virtual ~GPUPipeline() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
    };

    struct GPUGraphicsPipeline : GPUPipeline
    {
        virtual ~GPUGraphicsPipeline() = default;
    };

    struct GPUComputePipeline : GPUPipeline
    {
        virtual ~GPUComputePipeline() = default;
    };

    struct GPUShader
    {
        virtual ~GPUShader() = default;
    };

    struct GPUSemaphore
    {
        virtual ~GPUSemaphore() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
        virtual uint64_t GetValue() const = 0;
        virtual void Signal(uint64_t value) = 0;
        virtual bool Wait(uint64_t value, uint64_t timeout_ns = UINT64_MAX) const = 0;
    };

    struct GPUQueryPool
    {
        virtual ~GPUQueryPool() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
        virtual void Reset(uint32_t first, uint32_t count) = 0;
        virtual bool GetTimestamps(uint32_t first, uint32_t count, uint64_t* timestamps) const = 0;
    };

    struct GPUMemoryPool
    {
        virtual ~GPUMemoryPool() = default;
    };

    struct GPUSwapchain
    {
        virtual ~GPUSwapchain() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
        virtual GPUTexture* GetBackBufferTexture() const = 0;
        virtual bool AcquireNextBackBuffer() = 0;
        virtual void ResizeBackBuffers(uint32_t width, uint32_t height) = 0;
        virtual Vector2i GetBackBufferSize() const = 0;
        virtual GPUFormat GetFormat() const = 0;
        virtual uint32_t GetImageCount() const = 0;
        virtual uint32_t GetCurrentImageIndex() const = 0;
        virtual void SetPresentMode(GPUPresentMode mode) = 0;
    };

    struct GPUCommandAllocator
    {
        virtual ~GPUCommandAllocator() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
        virtual GPUQueueType GetQueueType() const = 0;
        virtual void Reset() = 0;
    };

    struct GPUCommandList
    {
        virtual ~GPUCommandList() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
        virtual void Begin() = 0;
        virtual void End() = 0;
        virtual void BeginRenderPass(const GPURenderPass* rendering_info) = 0;
        virtual void EndRenderPass() = 0;
        virtual void SetGraphicsPipeline(const GPUGraphicsPipeline* pipeline) = 0;
        virtual void SetComputePipeline(const GPUComputePipeline* compute_pipeline) = 0;
        virtual void SetViewport(float x, float y, float width, float height, float min_depth, float max_depth) = 0;
        virtual void SetScissor(int32_t x, int32_t y, uint32_t width, uint32_t height) = 0;
        virtual void SetPushConstants(const void* data, uint32_t size) = 0;
        virtual void SetIndexBuffer(const GPUBuffer* buffer, uint64_t offset) = 0;
        virtual void Draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance) = 0;
        virtual void DrawIndexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) = 0;
        virtual void DrawIndirect(const GPUBuffer* buffer, uint64_t offset, uint32_t draw_count) = 0;
        virtual void DrawIndexedIndirect(const GPUBuffer* buffer, uint64_t offset, uint32_t draw_count) = 0;
        virtual void DrawIndexedIndirectCount(const GPUBuffer* buffer, uint64_t offset, const GPUBuffer* count_buffer, uint64_t count_offset, uint32_t max_draw_count) = 0;
        virtual void Dispatch(uint32_t x, uint32_t y, uint32_t z) = 0;
        virtual void DispatchIndirect(const GPUBuffer* buffer, uint64_t offset) = 0;
        virtual void FillBuffer(GPUBuffer* buffer, uint64_t size, uint64_t offset, uint32_t value) = 0;
        virtual void CopyBufferToBuffer(const GPUBuffer* src, GPUBuffer* dst, uint64_t size, uint64_t src_offset, uint64_t dst_offset) = 0;
        virtual void CopyBufferToTexture(const GPUBuffer* src, uint64_t src_offset, GPUTexture* dst, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer) = 0;
        virtual void CopyTextureToBuffer(const GPUTexture* src, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer, GPUBuffer* dst, uint64_t dst_offset) = 0;
        virtual void CopyTextureToTexture(const GPUTexture* src, GPUTexture* dst, uint32_t width, uint32_t height) = 0;
        virtual void Barrier(const GPUBufferBarrier* buffer_barriers, uint32_t buffer_barrier_count, const GPUTextureBarrier* texture_barriers, uint32_t texture_barrier_count) = 0;
        virtual void BuildAccelerationStructure(const GPUAccelerationStructureBuilder* builder, GPUAccelerationStructure* destination, GPUBuffer* scratch) = 0;
        virtual void BeginLabel(const char* name) = 0;
        virtual void EndLabel() = 0;
        virtual void WriteTimestamp(GPUQueryPool* pool, uint32_t index) = 0;

        void Barrier(const GPUBufferBarrier& barrier) { Barrier(&barrier, 1, nullptr, 0); }
        void Barrier(const GPUTextureBarrier& barrier) { Barrier(nullptr, 0, &barrier, 1); }
    };

    struct GPUQueue
    {
        virtual ~GPUQueue() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
        virtual GPUQueueType GetType() const = 0;
        virtual void Submit(const GPUSubmitInfo& info) = 0;
        virtual bool Present(GPUSwapchain* swapchain) = 0;
        virtual void WaitIdle() = 0;
    };

    class IRHI
    {
    public:
        virtual ~IRHI() = default;

        virtual GPUAdapter GetAdapter() const = 0;
        virtual GPUQueue* GetQueue(GPUQueueType type) = 0;

        virtual GPUBuffer* CreateBuffer(const GPUBufferDesc& buffer_desc) = 0;
        virtual GPUTexture* CreateTexture(const GPUTextureDesc& texture_desc) = 0;
        virtual GPUTextureCopyFootprint GetTextureCopyFootprint(const GPUTextureDesc& desc, uint32_t mip, uint32_t layer) const;
        virtual GPUSampler* CreateSampler(const GPUSamplerDesc& sampler_desc) = 0;
        virtual GPUGraphicsPipeline* CreateGraphicsPipeline(const GPUGraphicsPipelineDesc& pipeline_desc) = 0;
        virtual GPUComputePipeline* CreateComputePipeline(const GPUComputePipelineDesc& pipeline_desc) = 0;
        virtual GPUShader* CreateShader(const GPUShaderDesc& shader_desc) = 0;
        virtual GPUSwapchain* CreateSwapchain(const GPUSwapchainDesc& desc) = 0;
        virtual GPUCommandAllocator* CreateCommandAllocator(GPUQueueType queue_type) = 0;
        virtual GPUCommandList* CreateCommandList(GPUCommandAllocator* allocator) = 0;
        virtual GPUSemaphore* CreateSemaphore(uint64_t initial_value = 0) = 0;
        virtual GPUMemoryPool* CreateMemoryPool(const GPUMemoryPoolDesc& desc) = 0;
        virtual GPUQueryPool* CreateQueryPool(uint32_t count) = 0;

        virtual GPUAccelerationStructureBuilder* CreateAccelerationStructureBuilder(GPUAccelerationStructureType type) = 0;
        virtual GPUAccelerationStructure* CreateAccelerationStructure(GPUAccelerationStructureType type, GPUBuffer* buffer) = 0;
        virtual void WriteAccelerationStructureInstance(void* destination, const GPUAccelerationStructureInstance& instance) = 0;

        virtual void SetTexture(uint32_t index, const GPUTexture* texture, uint32_t mip = ALL_MIPS) = 0;
        virtual void SetRWTexture(uint32_t index, const GPUTexture* texture, uint32_t mip = 0) = 0;
        virtual void SetSampler(uint32_t index, const GPUSampler* sampler) = 0;
        virtual void SetAccelerationStructure(uint32_t index, const GPUAccelerationStructure* acceleration_structure) = 0;

        virtual bool WaitSemaphores(const GPUSemaphore* const* semaphores, const uint64_t* values, uint32_t count, bool wait_all = true, uint64_t timeout_ns = UINT64_MAX) const = 0;
        virtual void WaitIdle() = 0;
        virtual uint64_t GetMemoryPoolUsage(const GPUMemoryPool* pool) const = 0;
    };

    bool IsDriverAvailable(GPUDriver driver);
    GPUDriver GetDriver();
    void Initialize(GPUDriver driver);
    void Shutdown();

    IRHI* GetRHI();
    void SetRHI(IRHI* rhi);

    template <typename T>
    T* CastRHI() { return static_cast<T*>(GetRHI()); }

    GPUPresentMode GetPresentMode(EVSyncMode mode);

    static constexpr uint32_t MAX_COLOR_ATTACHMENT_COUNT = 8;
    static constexpr uint32_t TEXTURE_COUNT = 16384;
    static constexpr uint32_t RW_TEXTURE_COUNT = 1024;
    static constexpr uint32_t SAMPLER_COUNT = 1024;
    static constexpr uint32_t PUSH_CONSTANT_SIZE = 128;
}
