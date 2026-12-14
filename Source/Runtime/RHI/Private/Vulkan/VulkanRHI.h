#pragma once

#include "Common/RHI.h"
#include "VulkanLoader.h"

#include <vector>

namespace RHI
{
    struct VulkanGPUBuffer final : GPUBuffer
    {
        ~VulkanGPUBuffer() override;

        void SetDebugName(const char* debug_name) override;
        uint64_t GetVirtualAddress() const override;
        uint64_t GetSize() const override;
        void* Lock() override;
        void Unlock() override;

        VkBuffer buffer = VK_NULL_HANDLE;
        VmaAllocation allocation = nullptr;
        uint64_t virtual_address = 0;
        uint64_t size = 0;
    };

    struct VulkanGPUAccelerationStructure final : GPUAccelerationStructure
    {
        ~VulkanGPUAccelerationStructure() override;

        void SetDebugName(const char* debug_name) override;

        VkAccelerationStructureKHR acceleration_structure = VK_NULL_HANDLE;
        uint64_t address = 0;
    };

    struct VulkanGPUAccelerationStructureBuilder final : GPUAccelerationStructureBuilder
    {
        explicit VulkanGPUAccelerationStructureBuilder(GPUAccelerationStructureType type);

        void AddTriangles(const GPUAccelerationStructureTriangles& triangles) override;
        void SetInstances(const GPUBuffer* instance_buffer, uint64_t offset, uint32_t count) override;
        GPUAccelerationStructureSizes GetSizes() const override;

        VkAccelerationStructureBuildGeometryInfoKHR GetBuildInfo() const;

        VkAccelerationStructureBuildGeometryInfoKHR build_info = {};
        std::vector<VkAccelerationStructureGeometryKHR> geometries;
        std::vector<uint32_t> primitive_counts;
        std::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
    };

    struct VulkanGPUTexture final : GPUTexture
    {
        ~VulkanGPUTexture() override;

        void SetDebugName(const char* debug_name) override;
        uint64_t GetSize() const override;

        VkImageView GetSRV(uint32_t mip) const;
        VkImageView GetRTV(uint32_t mip, uint32_t layer) const;
        VkImageView GetDSV(uint32_t mip, uint32_t layer) const;

        VkImage texture = VK_NULL_HANDLE;
        VmaAllocation allocation = nullptr;
        VkImageAspectFlags aspect_mask = VK_IMAGE_ASPECT_COLOR_BIT;

        std::vector<VkImageView> srvs;
        std::vector<VkImageView> rtvs;
        std::vector<VkImageView> dsvs;
        std::vector<VkImageView> uavs;

        uint64_t size = 0;
        uint32_t mip_level_count = 1;
        uint32_t layer_count = 1;
    };

    struct VulkanGPUSampler final : GPUSampler
    {
        ~VulkanGPUSampler() override;

        void SetDebugName(const char* debug_name) override;

        VkSampler sampler = VK_NULL_HANDLE;
    };

    struct VulkanGPUShader final : GPUShader
    {
        ~VulkanGPUShader() override;

        VkShaderModule module = VK_NULL_HANDLE;
        VkShaderStageFlagBits stage = VK_SHADER_STAGE_VERTEX_BIT;
    };

    struct VulkanGPUGraphicsPipeline final : GPUGraphicsPipeline
    {
        ~VulkanGPUGraphicsPipeline() override;

        void SetDebugName(const char* debug_name) override;

        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    struct VulkanGPUComputePipeline final : GPUComputePipeline
    {
        ~VulkanGPUComputePipeline() override;

        void SetDebugName(const char* debug_name) override;

        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    struct VulkanGPUSemaphore final : GPUSemaphore
    {
        ~VulkanGPUSemaphore() override;

        void SetDebugName(const char* debug_name) override;
        uint64_t GetValue() const override;
        void Signal(uint64_t value) override;
        bool Wait(uint64_t value, uint64_t timeout_ns = UINT64_MAX) const override;

        VkSemaphore semaphore = VK_NULL_HANDLE;
    };

    struct VulkanGPUQueryPool final : GPUQueryPool
    {
        ~VulkanGPUQueryPool() override;

        void SetDebugName(const char* debug_name) override;
        void Reset(uint32_t first, uint32_t count) override;
        bool GetTimestamps(uint32_t first, uint32_t count, uint64_t* timestamps) const override;

        VkQueryPool pool = VK_NULL_HANDLE;
    };

    struct VulkanGPUMemoryPool final : GPUMemoryPool
    {
        ~VulkanGPUMemoryPool() override;

        VmaPool pool = nullptr;
        bool dedicated = false;
    };

    struct VulkanGPUSwapchain final : GPUSwapchain
    {
        ~VulkanGPUSwapchain() override;

        void SetDebugName(const char* debug_name) override;
        GPUTexture* GetBackBufferTexture() const override;
        bool AcquireNextBackBuffer() override;
        void ResizeBackBuffers(uint32_t width, uint32_t height) override;
        Vector2i GetBackBufferSize() const override;
        GPUFormat GetFormat() const override;
        uint32_t GetImageCount() const override;
        uint32_t GetCurrentImageIndex() const override;
        void SetPresentMode(GPUPresentMode mode) override;

        VkSwapchainKHR swapchain = VK_NULL_HANDLE;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        GPUFormat format = GPUFormat::Unknown;
        uint32_t max_frames_in_flight = 3;
        uint32_t current_image_index = 0;
        uint32_t acquire_slot = 0;
        bool acquired_pending_submit = false;
        VkExtent2D extent = {};
        VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;

        std::vector<VulkanGPUTexture*> textures;
        std::vector<VkSemaphore> acquire_semaphores;
        std::vector<VkSemaphore> present_semaphores;
    };

    struct VulkanGPUCommandAllocator final : GPUCommandAllocator
    {
        ~VulkanGPUCommandAllocator() override;

        void SetDebugName(const char* debug_name) override;
        GPUQueueType GetQueueType() const override;
        void Reset() override;

        VkCommandPool pool = VK_NULL_HANDLE;
        GPUQueueType queue_type = GPUQueueType::Graphics;
    };

    struct VulkanGPUCommandList final : GPUCommandList
    {
        ~VulkanGPUCommandList() override;

        void SetDebugName(const char* debug_name) override;
        void Begin() override;
        void End() override;
        void BeginRenderPass(const GPURenderPass* rendering_info) override;
        void EndRenderPass() override;
        void SetGraphicsPipeline(const GPUGraphicsPipeline* pipeline) override;
        void SetComputePipeline(const GPUComputePipeline* compute_pipeline) override;
        void SetViewport(float x, float y, float width, float height, float min_depth, float max_depth) override;
        void SetScissor(int32_t x, int32_t y, uint32_t width, uint32_t height) override;
        void SetPushConstants(const void* data, uint32_t size) override;
        void SetIndexBuffer(const GPUBuffer* buffer, uint64_t offset) override;
        void Draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance) override;
        void DrawIndexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) override;
        void DrawIndirect(const GPUBuffer* buffer, uint64_t offset, uint32_t draw_count) override;
        void DrawIndexedIndirect(const GPUBuffer* buffer, uint64_t offset, uint32_t draw_count) override;
        void DrawIndexedIndirectCount(const GPUBuffer* buffer, uint64_t offset, const GPUBuffer* count_buffer, uint64_t count_offset, uint32_t max_draw_count) override;
        void Dispatch(uint32_t x, uint32_t y, uint32_t z) override;
        void DispatchIndirect(const GPUBuffer* buffer, uint64_t offset) override;
        void FillBuffer(GPUBuffer* buffer, uint64_t size, uint64_t offset, uint32_t value) override;
        void CopyBufferToBuffer(const GPUBuffer* src, GPUBuffer* dst, uint64_t size, uint64_t src_offset, uint64_t dst_offset) override;
        void CopyBufferToTexture(const GPUBuffer* src, uint64_t src_offset, GPUTexture* dst, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer) override;
        void CopyTextureToBuffer(const GPUTexture* src, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer, GPUBuffer* dst, uint64_t dst_offset) override;
        void CopyTextureToTexture(const GPUTexture* src, GPUTexture* dst, uint32_t width, uint32_t height) override;
        void Barrier(const GPUBufferBarrier* buffer_barriers, uint32_t buffer_barrier_count, const GPUTextureBarrier* texture_barriers, uint32_t texture_barrier_count) override;
        void BuildAccelerationStructure(const GPUAccelerationStructureBuilder* builder, GPUAccelerationStructure* destination, GPUBuffer* scratch) override;
        void BeginLabel(const char* name) override;
        void EndLabel() override;
        void WriteTimestamp(GPUQueryPool* pool, uint32_t index) override;

        VkCommandBuffer command_buffer = VK_NULL_HANDLE;
        VkCommandPool owner_pool = VK_NULL_HANDLE;
        GPUQueueType queue_type = GPUQueueType::Graphics;
    };

    struct VulkanGPUQueue final : GPUQueue
    {
        void SetDebugName(const char* debug_name) override;
        GPUQueueType GetType() const override;
        void Submit(const GPUSubmitInfo& info) override;
        bool Present(GPUSwapchain* swapchain) override;
        void WaitIdle() override;

        VkQueue queue = VK_NULL_HANDLE;
        GPUQueueType type = GPUQueueType::Graphics;
    };

    class VulkanRHI final : public IRHI
    {
    public:
        VulkanRHI();
        ~VulkanRHI() override;

        GPUAdapter GetAdapter() const override;
        GPUQueue* GetQueue(GPUQueueType type) override;

        GPUBuffer* CreateBuffer(const GPUBufferDesc& buffer_desc) override;
        GPUTexture* CreateTexture(const GPUTextureDesc& texture_desc) override;
        GPUSampler* CreateSampler(const GPUSamplerDesc& sampler_desc) override;
        GPUGraphicsPipeline* CreateGraphicsPipeline(const GPUGraphicsPipelineDesc& pipeline_desc) override;
        GPUComputePipeline* CreateComputePipeline(const GPUComputePipelineDesc& pipeline_desc) override;
        GPUShader* CreateShader(const GPUShaderDesc& shader_desc) override;
        GPUSwapchain* CreateSwapchain(const GPUSwapchainDesc& desc) override;
        GPUCommandAllocator* CreateCommandAllocator(GPUQueueType queue_type) override;
        GPUCommandList* CreateCommandList(GPUCommandAllocator* allocator) override;
        GPUSemaphore* CreateSemaphore(uint64_t initial_value = 0) override;
        GPUMemoryPool* CreateMemoryPool(const GPUMemoryPoolDesc& desc) override;
        GPUQueryPool* CreateQueryPool(uint32_t count) override;
        GPUAccelerationStructureBuilder* CreateAccelerationStructureBuilder(GPUAccelerationStructureType type) override;
        GPUAccelerationStructure* CreateAccelerationStructure(GPUAccelerationStructureType type, GPUBuffer* buffer) override;
        void WriteAccelerationStructureInstance(void* destination, const GPUAccelerationStructureInstance& instance) override;

        void SetTexture(uint32_t index, const GPUTexture* texture, uint32_t mip = ALL_MIPS) override;
        void SetRWTexture(uint32_t index, const GPUTexture* texture, uint32_t mip = 0) override;
        void SetSampler(uint32_t index, const GPUSampler* sampler) override;
        void SetAccelerationStructure(uint32_t index, const GPUAccelerationStructure* acceleration_structure) override;

        bool WaitSemaphores(const GPUSemaphore* const* semaphores, const uint64_t* values, uint32_t count, bool wait_all = true, uint64_t timeout_ns = UINT64_MAX) const override;
        void WaitIdle() override;
        uint64_t GetMemoryPoolUsage(const GPUMemoryPool* pool) const override;

    private:
        VulkanGPUQueue graphics_queue;
        VulkanGPUQueue compute_queue;
        VulkanGPUQueue transfer_queue;
    };
}
