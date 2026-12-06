#pragma once

#include "Common/RHITypes.h"

#include <Math/Vector.h>

namespace RHI
{
    // RHI Resource Ownership
    // All RHI resources (buffers, textures, etc.) are created via IRHI factory methods
    // (e.g. CreateBuffer) and destroyed by deleting the returned pointer. Resources
    // clean up their underlying API objects in their destructors. There are no
    // explicit Destroy methods on the RHI interface.

    struct GPUBuffer
    {
        virtual ~GPUBuffer() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
        // The native GPU virtual address, stable for this buffer's lifetime.
        // Interior addresses are formed by adding byte offsets within the buffer.
        // Shader-side address dereferencing is backend-specific. D3D12 uses
        // native addresses for API bindings and descriptor indices in shaders.
        // All GPU accesses must finish before the buffer or its address is retired.
        virtual uint64_t GetVirtualAddress() const = 0;

        virtual void* Lock() = 0;
        virtual void Unlock() = 0;
    };

    struct GPUBufferView
    {
        virtual ~GPUBufferView() = default;
    };

    // Spans the buffer it is created in, which has GPUBufferFlag::AccelerationStructure
    // and outlives it.
    struct GPUAccelerationStructure
    {
        virtual ~GPUAccelerationStructure() = default;

        virtual void SetDebugName(const char* debug_name) = 0;
    };

    // The geometry a build reads, which also gives the sizes the structure and the
    // build need. A bottom level builder takes the triangles of each geometry added,
    // and a top level one the instances in a buffer, written in the form the API
    // takes them. The builder holds the addresses of the buffers it is given, so it
    // is only valid until they are replaced.
    struct GPUAccelerationStructureBuilder
    {
        virtual ~GPUAccelerationStructureBuilder() = default;

        // Bottom level only.
        virtual void AddTriangles(const GPUAccelerationStructureTriangles& triangles) = 0;

        // Top level only: the count instances from the offset of the buffer.
        virtual void SetInstances(const GPUBuffer* instance_buffer, uint64_t offset, uint32_t count) = 0;

        virtual GPUAccelerationStructureSizes GetSizes() const = 0;
    };

    struct GPUTexture
    {
        virtual ~GPUTexture() = default;
        
        virtual void SetDebugName(const char* debug_name) = 0;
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

    // A counter the GPU raises as the work submitted before it finishes, which is
    // a timeline semaphore in Vulkan and an ID3D12Fence in D3D12. A submission
    // signals the value it was given once all of its work is done, so a value
    // being reached means everything submitted with it and before it on that
    // queue has completed.
    struct GPUFence
    {
        virtual ~GPUFence() = default;

        virtual void SetDebugName(const char* debug_name) = 0;

        // The highest value the GPU has signalled. Never blocks.
        virtual uint64_t GetCompletedValue() const = 0;

        // Blocks the calling thread until the GPU has signalled the value.
        virtual void Wait(uint64_t value) const = 0;
    };

    // Memory resources are created in by naming the pool in their desc. Every
    // resource created in the pool is destroyed before the pool.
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
        virtual bool PresentBackBuffer() = 0;
        // Makes the back buffers again at the extent. A swapchain with a surface takes the
        // extent the surface decides where it decides one, which is that of its window.
        virtual void ResizeBackBuffers(uint32_t width, uint32_t height) = 0;
        virtual Vector2i GetBackBufferSize() = 0;

        // Only records the mode, falling back to one the surface supports. It takes
        // effect on the next ResizeBackBuffers.
        virtual void SetPresentMode(GPUPresentMode mode) = 0;
    };

    struct GPUCommandList
    {
        virtual ~GPUCommandList() = default;

        virtual void Begin() = 0;
        virtual void End() = 0;
        virtual void BeginRenderPass(GPURenderPass* rendering_info) = 0;
        virtual void EndRenderPass() = 0;
        virtual void SetGraphicsPipeline(const GPUGraphicsPipeline* pipeline) = 0;
        virtual void SetComputePipeline(const GPUComputePipeline* computePipeline) = 0;
        virtual void SetViewport(float x, float y, float width, float height, float min_depth, float max_depth) = 0;
        virtual void SetScissor(int32_t x, int32_t y, uint32_t width, uint32_t height) = 0;
        virtual void SetPushConstants(const void* data, uint32_t size) = 0;
        virtual void SetIndexBuffer(const GPUBuffer* buffer, uint64_t offset) = 0;
        virtual void Draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance) = 0;
        virtual void DrawIndexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance) = 0;
        virtual void DrawIndirect(const GPUBuffer* buffer, uint64_t offset, uint32_t draw_count) = 0;
        virtual void DrawIndexedIndirectCount(const GPUBuffer* buffer, uint64_t offset, const GPUBuffer* count_buffer, uint64_t count_offset, uint32_t max_draw_count) = 0;
        virtual void Dispatch(uint32_t x, uint32_t y, uint32_t z) = 0;
        virtual void FillBuffer(GPUBuffer* buffer, uint64_t size, uint64_t offset, uint32_t value) = 0;
        virtual void CopyBufferToBuffer(GPUBuffer* src, GPUBuffer* dst, uint64_t size, uint64_t src_offset, uint64_t dst_offset) = 0;
        // Source alignment and row packing follow GetTextureCopyFootprint.
        virtual void CopyBufferToTexture(GPUBuffer* src, uint64_t src_offset, GPUTexture* dst, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer) = 0;
        // Destination alignment and row packing follow GetTextureCopyFootprint. The
        // texture is in the TransferSrc layout.
        virtual void CopyTextureToBuffer(GPUTexture* src, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer, GPUBuffer* dst, uint64_t dst_offset) = 0;
        virtual void CopyTextureToTexture(GPUTexture* src, GPUTexture* dst, uint32_t width, uint32_t height) = 0;
        virtual void Barrier(const GPUBufferBarrier* buffer_barriers, uint32_t buffer_barrier_count, const GPUTextureBarrier* texture_barriers, uint32_t texture_barrier_count) = 0;
        // Builds into the destination with the scratch memory the sizes asked for,
        // which is a storage buffer. Builds that share scratch memory need a barrier
        // on it between them.
        virtual void BuildAccelerationStructure(const GPUAccelerationStructureBuilder* builder, GPUAccelerationStructure* destination, GPUBuffer* scratch) = 0;
        // Each writes the next timestamp of the frame and returns its index.
        virtual uint32_t BeginTimelineQuery() = 0;
        virtual uint32_t EndTimelineQuery() = 0;
        virtual void BeginPipelineQuery() = 0;
        virtual void EndPipelineQuery() = 0;
        // Names the commands between them, which a GPU profiler shows as a group.
        virtual void BeginLabel(const char* name) = 0;
        virtual void EndLabel() = 0;

        void Barrier(const GPUBufferBarrier& barrier)
        {
            Barrier(&barrier, 1, nullptr, 0);
        }

        void Barrier(const GPUTextureBarrier& barrier)
        {
            Barrier(nullptr, 0, &barrier, 1);
        }
    };

	class IRHI
	{
    public:
        virtual ~IRHI() = default;

        virtual GPUAdapter GetAdapater() const = 0;

        virtual GPUBuffer* CreateBuffer(const GPUBufferDesc& buffer_desc) = 0;
        virtual GPUTexture* CreateTexture(const GPUTextureDesc& texture_desc) = 0;
        // The transfer-buffer layout of one mip/layer. The default is tightly
        // packed; backends with copy alignment requirements override it.
        virtual GPUTextureCopyFootprint GetTextureCopyFootprint(const GPUTextureDesc& desc, uint32_t mip, uint32_t layer) const
        {
            return GetTightlyPackedTextureCopyFootprint(desc, mip, layer);
        }
        virtual GPUSampler* CreateSampler(const GPUSamplerDesc& sampler_desc) = 0;
        virtual GPUGraphicsPipeline* CreateGraphicsPipeline(const GPUGraphicsPipelineDesc& pipeline_desc) = 0;
        virtual GPUComputePipeline* CreateComputePipeline(const GPUComputePipelineDesc& pipeline_desc) = 0;
        virtual GPUShader* CreateShader(const GPUShaderDesc& pipeline_desc) = 0;
        virtual GPUSwapchain* CreateSwapchain(const GPUSwapchainDesc& desc) = 0;
        virtual GPUCommandList* CreateCommandList(const GPUCommandListDesc& desc) = 0;
        virtual GPUFence* CreateFence() = 0;
        virtual GPUMemoryPool* CreateMemoryPool(const GPUMemoryPoolDesc& desc) = 0;

        virtual GPUAccelerationStructureBuilder* CreateAccelerationStructureBuilder(GPUAccelerationStructureType type) = 0;
        virtual GPUAccelerationStructure* CreateAccelerationStructure(GPUAccelerationStructureType type, GPUBuffer* buffer) = 0;
        virtual void WriteAccelerationStructureInstance(void* destination, const GPUAccelerationStructureInstance& instance) = 0;

        // Global bindless tables. Storage buffers support both reads and writes.
        // Slots and resources stay live until all GPU accesses finish; the caller
        // synchronizes replacement and reuse. Registration never waits for work.
        virtual void SetTexture(uint32_t index, const GPUTexture* texture) = 0;
        virtual void SetRWTexture(uint32_t index, const GPUTexture* texture, uint32_t mip) = 0;
        virtual void SetBuffer(uint32_t index, const GPUBuffer* buffer) = 0;
        virtual void SetSampler(uint32_t index, const GPUSampler* sampler) = 0;
        virtual void SetAccelerationStructure(uint32_t index, const GPUAccelerationStructure* acceleration_structure) = 0;

        virtual void Submit(GPUCommandList* command_list, GPUSwapchain* swapchain) = 0;
        virtual void SubmitImmediate(GPUCommandList* command_list) = 0;

        // Submits the command list to the queue it was created for, without
        // waiting for it, and signals the fence to the value once it is done.
        virtual void Submit(GPUCommandList* command_list, GPUFence* fence, uint64_t value) = 0;

        // Makes the next Submit to the queue wait on the GPU until the fence reaches
        // the value, so its work sees what the signalling queue wrote.
        virtual void Wait(GPUQueueFlags queue, GPUFence* fence, uint64_t value) = 0;
        virtual void WaitIdle() = 0;

        virtual GPUTimingQueryResult GetTimingQueryResult() = 0;

        // Writes the timestamps of the frame that last used the current frame slot, in
        // milliseconds from the first, and returns how many there are. Call before the
        // frame's command list begins.
        virtual uint32_t GetTimestampResults(double* milliseconds, uint32_t capacity) = 0;
        virtual GPUPipelineQueryResult GetPipelineQueryResult() = 0;

        // The bytes the resources created in the pool take up.
        virtual uint64_t GetMemoryPoolUsage(const GPUMemoryPool* pool) const = 0;
	};

    // Whether this backend was compiled in, independent of hardware support.
    bool IsDriverAvailable(GPUDriver driver);
    GPUDriver GetDriver();
    void Initialize(GPUDriver driver);
    void Shutdown();

    // The RHI of the driver Initialize brought up, or none.
    IRHI* GetRHI();
    void SetRHI(IRHI* rhi);

    template<typename T>
    T* CastRHI() 
    {
        return static_cast<T>(GetRHI());
    }

    static constexpr uint32_t MAX_COLOR_ATTACHMENT_COUNT = 8;
    static constexpr uint32_t CONCURRENT_FRAME_COUNT = 3;
    static constexpr uint32_t MAX_TIMESTAMP_COUNT = 128;

    // The sizes of the bindless tables that SetTexture, SetRWTexture, SetBuffer and SetSampler
    // index, each from 0.
    static constexpr uint32_t TEXTURE_COUNT = 2048;
    static constexpr uint32_t RW_TEXTURE_COUNT = 64;
    static constexpr uint32_t BUFFER_COUNT = 32;
    static constexpr uint32_t SAMPLER_COUNT = 1024;
    static constexpr uint32_t PUSH_CONSTANT_SIZE = 128;

    // The frames presented since Initialize, which the backend raises as it presents.
    uint64_t GetFrameCounter();
    void SetFrameCounter(uint64_t frame_counter);

    #define CURRENT_FRAME RHI::GetCurrentFrame()

    inline static uint32_t GetCurrentFrame()
    {
        return GetFrameCounter() % CONCURRENT_FRAME_COUNT;
    }
};
