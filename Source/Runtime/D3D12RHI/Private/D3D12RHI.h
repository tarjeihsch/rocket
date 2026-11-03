#pragma once

#include <Common/RHI.h>
#include "D3D12RHIUtils.h"

namespace RHI
{
    using Microsoft::WRL::ComPtr;

    struct D3D12GPUBuffer : GPUBuffer
    {
        ~D3D12GPUBuffer();

        void SetDebugName(const char* debug_name) override;
        uint64_t GetVirtualAddress() const override;
        void* Lock() override;
        void Unlock() override;

        ComPtr<ID3D12Resource> resource;
        D3D12DescriptorHeap* view_heap = nullptr;
        uint32_t view = UINT32_MAX;
        void* mapped = nullptr;
    };

    struct D3D12GPUTexture : GPUTexture
    {
        ~D3D12GPUTexture();
        void SetDebugName(const char* debug_name) override;

        ComPtr<ID3D12Resource> resource;
        D3D12DescriptorHeap* view_heap = nullptr;
        uint32_t srv = UINT32_MAX;
        uint32_t srgb_srv = UINT32_MAX;
        std::vector<uint32_t> uavs;
    };

    struct D3D12GPUSampler : GPUSampler
    {
        ~D3D12GPUSampler();
        void SetDebugName(const char* debug_name) override;

        D3D12DescriptorHeap* view_heap = nullptr;
        uint32_t view = UINT32_MAX;
    };

    struct D3D12GPUShader : GPUShader
    {
        std::vector<uint8_t> bytecode;
        GPUShaderStageFlag::Bits stage = GPUShaderStageFlag::None;
    };

    struct D3D12GPUComputePipeline : GPUComputePipeline
    {
        void SetDebugName(const char* debug_name) override;

        ComPtr<ID3D12PipelineState> pipeline;
    };

    struct D3D12GPUFence : GPUFence
    {
        D3D12GPUFence();
        ~D3D12GPUFence();

        void SetDebugName(const char* debug_name) override;
        uint64_t GetCompletedValue() const override;
        void Wait(uint64_t value) const override;

        ComPtr<ID3D12Fence> fence;
        HANDLE event = nullptr;
        mutable std::mutex wait_mutex;
    };

    struct D3D12GPUQueue
    {
        ComPtr<ID3D12CommandQueue> queue;
        D3D12GPUFence completion;
        uint64_t value = 0;
        std::mutex mutex;

        struct WaitInfo
        {
            ComPtr<ID3D12Fence> fence;
            uint64_t value;
        };
        std::vector<WaitInfo> waits;
    };

    class D3D12RHI;

    struct D3D12GPUCommandList : GPUCommandList
    {
        void Begin() override;
        void End() override;
        void BeginRenderPass(GPURenderPass* rendering_info) override;
        void EndRenderPass() override;
        void SetGraphicsPipeline(const GPUGraphicsPipeline* pipeline) override;
        void SetComputePipeline(const GPUComputePipeline* pipeline) override;
        void SetViewport(float x, float y, float width, float height, float min_depth, float max_depth) override;
        void SetScissor(int32_t x, int32_t y, uint32_t width, uint32_t height) override;
        void SetPushConstants(const void* data, uint32_t size) override;
        void SetIndexBuffer(const GPUBuffer* buffer, uint64_t offset) override;
        void Draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance) override;
        void DrawIndexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) override;
        void DrawIndirect(const GPUBuffer* buffer, uint64_t offset, uint32_t draw_count) override;
        void DrawIndexedIndirectCount(const GPUBuffer* buffer, uint64_t offset, const GPUBuffer* count_buffer, uint64_t count_offset, uint32_t max_draw_count) override;
        void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
        void FillBuffer(GPUBuffer* buffer, uint64_t size, uint64_t offset, uint32_t value) override;
        void CopyBufferToBuffer(GPUBuffer* src, GPUBuffer* dst, uint64_t size, uint64_t src_offset, uint64_t dst_offset) override;
        void CopyBufferToTexture(GPUBuffer* src, uint64_t src_offset, GPUTexture* dst, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer) override;
        void CopyTextureToBuffer(GPUTexture* src, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer, GPUBuffer* dst, uint64_t dst_offset) override;
        void CopyTextureToTexture(GPUTexture* src, GPUTexture* dst, uint32_t width, uint32_t height) override;
        void Barrier(const GPUBufferBarrier* buffer_barriers, uint32_t buffer_barrier_count, const GPUTextureBarrier* texture_barriers, uint32_t texture_barrier_count) override;
        void BuildAccelerationStructure(const GPUAccelerationStructureBuilder* builder, GPUAccelerationStructure* destination, GPUBuffer* scratch) override;
        uint32_t BeginTimelineQuery() override;
        uint32_t EndTimelineQuery() override;
        void BeginPipelineQuery() override;
        void EndPipelineQuery() override;
        void BeginLabel(const char* name) override;
        void EndLabel() override;

        ID3D12GraphicsCommandList* GetCommands() const;
        void RequireCompute() const;

        D3D12RHI* rhi = nullptr;
        D3D12GPUQueue* queue = nullptr;
        GPUQueueFlags queue_flags = GPUQueueFlag::None;
        ComPtr<ID3D12CommandAllocator> allocators[CONCURRENT_FRAME_COUNT];
        ComPtr<ID3D12GraphicsCommandList> commands[CONCURRENT_FRAME_COUNT];
        uint64_t retire_values[CONCURRENT_FRAME_COUNT] = {};
        uint32_t slot = CONCURRENT_FRAME_COUNT - 1;
        bool recording = false;
        bool closed = false;
        bool compute_pipeline_set = false;
    };

    struct D3D12GPUCommandList;

    class D3D12RHI final : public IRHI
    {
    public:
        D3D12RHI();

        GPUAdapter GetAdapater() const override;
        GPUBuffer* CreateBuffer(const GPUBufferDesc& desc) override;
        GPUTexture* CreateTexture(const GPUTextureDesc& desc) override;
        GPUTextureCopyFootprint GetTextureCopyFootprint(const GPUTextureDesc& desc, uint32_t mip, uint32_t layer) const override;
        GPUSampler* CreateSampler(const GPUSamplerDesc& desc) override;
        GPUGraphicsPipeline* CreateGraphicsPipeline(const GPUGraphicsPipelineDesc& desc) override;
        GPUComputePipeline* CreateComputePipeline(const GPUComputePipelineDesc& desc) override;
        GPUShader* CreateShader(const GPUShaderDesc& desc) override;
        GPUSwapchain* CreateSwapchain(const GPUSwapchainDesc& desc) override;
        GPUCommandList* CreateCommandList(const GPUCommandListDesc& desc) override;
        GPUFence* CreateFence() override;
        GPUMemoryPool* CreateMemoryPool(const GPUMemoryPoolDesc& desc) override;
        GPUAccelerationStructureBuilder* CreateAccelerationStructureBuilder(GPUAccelerationStructureType type) override;
        GPUAccelerationStructure* CreateAccelerationStructure(GPUAccelerationStructureType type, GPUBuffer* buffer) override;
        void WriteAccelerationStructureInstance(void* destination, const GPUAccelerationStructureInstance& instance) override;

        void SetTexture(uint32_t index, const GPUTexture* texture) override;
        void SetRWTexture(uint32_t index, const GPUTexture* texture, uint32_t mip) override;
        void SetBuffer(uint32_t index, const GPUBuffer* buffer) override;
        void SetSampler(uint32_t index, const GPUSampler* sampler) override;
        void SetAccelerationStructure(uint32_t index, const GPUAccelerationStructure* acceleration_structure) override;

        void Submit(GPUCommandList* command_list, GPUSwapchain* swapchain) override;
        void SubmitImmediate(GPUCommandList* command_list) override;
        void Submit(GPUCommandList* command_list, GPUFence* fence, uint64_t value) override;
        void Wait(GPUQueueFlags queue, GPUFence* fence, uint64_t value) override;
        void WaitIdle() override;

        GPUTimingQueryResult GetTimingQueryResult() override;
        uint32_t GetTimestampResults(double* milliseconds, uint32_t capacity) override;
        GPUPipelineQueryResult GetPipelineQueryResult() override;
        uint64_t GetMemoryPoolUsage(const GPUMemoryPool* pool) const override;

    private:
        friend struct D3D12GPUCommandList;

        void InitializeDevice();
        void InitializeQueues();
        void InitializeDescriptors();
        void InitializeRootSignature();
        void CreateTextureViews(const GPUTextureDesc& desc, D3D12GPUTexture& texture);
        D3D12GPUQueue& GetQueue(GPUQueueFlags flags);
        uint64_t SubmitCommands(D3D12GPUCommandList* list, D3D12GPUFence* fence, uint64_t value);
        void CheckValidation() const;

        ComPtr<ID3D12Device> device;
        ComPtr<ID3D12RootSignature> root_signature;
        D3D12DescriptorHeap resource_heap;
        D3D12DescriptorHeap sampler_heap;
        D3D12DescriptorHeap resource_views;
        D3D12DescriptorHeap sampler_views;
        D3D12GPUQueue queues[3];
        GPUAdapter adapter = {};
    };
}
