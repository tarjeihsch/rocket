#pragma once

#include <cstdint>

#if RK_PLATFORM_WINDOWS
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <wtypes.h>
#endif

namespace RHI
{
    struct GPUBuffer;
    struct GPUTexture;
    struct GPUShader;
    struct GPUMemoryPool;
    struct GPUAccelerationStructure;
    struct GPUSemaphore;
    struct GPUQueryPool;
    struct GPUCommandAllocator;
    struct GPUCommandList;
    struct GPUSwapchain;

    enum class GPUDriver : uint8_t
    {
        Unknown,
        Vulkan
    };

    enum class GPUFormat : uint8_t
    {
        Unknown,
        RGBA8_UNORM,
        RGBA8_SRGB,
        BGRA8_UNORM,
        BGRA8_SRGB,
        R16_FLOAT,
        RG16_FLOAT,
        RGBA16_FLOAT,
        R11G11B10_FLOAT,
        R32_FLOAT,
        RG32_FLOAT,
        RGB32_FLOAT,
        RGBA32_FLOAT,
        RGBA32_UINT,
        RGBA32_SINT,
        RGB32_UINT,
        RGB32_SINT,
        R32_UINT,
        BC5_UNORM,
        BC7_UNORM,
        BC7_SRGB,
        D16_UNORM,
        D32_FLOAT,
        D24_UNORM_S8,
        D32_FLOAT_S8
    };

    enum class GPUAccessType
    {
        Undefined,
        General,
        VertexShaderRead,
        FragmentShaderRead,
        GraphicsShaderRead,
        ComputeShaderRead,
        ComputeShaderWrite,
        ComputeShaderReadWrite,
        IndirectArgument,
        IndexRead,
        TransferSrc,
        TransferDst,
        AccelerationStructureBuild,
        AccelerationStructureRead
    };

    enum class GPUTextureLayout
    {
        Undefined,
        General,
        ColorAttachment,
        DepthAttachment,
        ShaderReadOnly,
        TransferSrc,
        TransferDst,
        Present
    };

    namespace GPUPipelineStageFlag
    {
        enum Bits : uint32_t
        {
            None                  = 0U,
            TopOfPipe             = 1U << 0,
            VertexShader          = 1U << 1,
            FragmentShader        = 1U << 2,
            ComputeShader         = 1U << 3,
            ColorAttachmentOutput = 1U << 4,
            Transfer              = 1U << 5,
            AllGraphics           = 1U << 6,
            AllCommands           = 1U << 7,
            BottomOfPipe          = 1U << 8
        };
    }

    using GPUPipelineStageFlags = uint32_t;

    enum class GPUQueueType : uint8_t
    {
        None = 0,
        Graphics,
        Compute,
        Transfer
    };

    enum class GPUHeapType
    {
        Unknown,
        Default,
        Upload,
        Readback
    };

    enum class GPUTextureDimension
    {
        Unknown,
        Texture1D,
        Texture2D,
        Texture3D,
        TextureCube
    };

    enum class GPUAdapterVendor
    {
        Unknown = 0x0,
        AMD     = 0x1002,
        NVIDIA  = 0x10DE,
        APPLE   = 0x106B,
        INTEL   = 0x8086
    };

    enum class GPUPrimitiveTopology
    {
        Unknown,
        TriangleList,
        TriangleStrip,
        LineList,
        LineStrip,
        PointList
    };

    enum class GPUCullMode
    {
        None,
        Front,
        Back
    };

    enum class GPUFrontFace
    {
        Unknown,
        Clockwise,
        CounterClockwise
    };

    enum class GPUPolygonMode
    {
        Unknown,
        Fill,
        Line,
        Point
    };

    enum class GPUPresentMode
    {
        Unknown = 0,
        Immediate,
        FIFO,
        FIFOAdaptive,
        Mailbox
    };

    enum class GPUCompareOp
    {
        Never,
        Less,
        Equal,
        LessOrEqual,
        Greater,
        NotEqual,
        GreaterOrEqual,
        Always
    };

    enum class GPUBlendFactor
    {
        Zero,
        One,
        SrcColor,
        OneMinusSrcColor,
        DstColor,
        OneMinusDstColor,
        SrcAlpha,
        OneMinusSrcAlpha,
        DstAlpha,
        OneMinusDstAlpha
    };

    enum class GPUBlendOp
    {
        Add,
        Subtract,
        ReverseSubtract,
        Min,
        Max
    };

    enum class GPULoadOp
    {
        Unknown,
        Load,
        Clear,
        DontCare
    };

    enum class GPUStoreOp
    {
        Unknown,
        Store,
        DontCare
    };

    enum class GPUFilter
    {
        Nearest,
        Linear
    };

    enum class GPUSamplerAddressMode
    {
        Repeat,
        MirroredRepeat,
        ClampToEdge,
        ClampToBorder
    };

    enum class GPUSamplerReductionMode
    {
        WeightedAverage,
        Min,
        Max
    };

    enum class GPUBorderColor
    {
        TransparentBlack,
        OpaqueBlack,
        OpaqueWhite
    };

    namespace GPUBufferFlag
    {
        enum Bits : uint32_t
        {
            None                  = 0U,
            Vertex                = 1U << 0,
            Index                 = 1U << 1,
            Storage               = 1U << 2,
            Uniform               = 1U << 3,
            Indirect              = 1U << 4,
            AccelerationStructure = 1U << 5
        };
    }

    using GPUBufferFlags = uint32_t;

    namespace GPUTextureFlag
    {
        enum Bits : uint32_t
        {
            None         = 0U,
            RenderTarget = 1U << 0,
            DepthTarget  = 1U << 1,
            SRV          = 1U << 2,
            UAV          = 1U << 3,
            TransferSrc  = 1U << 4,
            TransferDst  = 1U << 5
        };
    }

    using GPUTextureFlags = uint32_t;

    namespace GPUShaderStageFlag
    {
        enum Bits : uint32_t
        {
            None     = 0U,
            Vertex   = 1U << 0,
            Fragment = 1U << 1,
            Compute  = 1U << 2,
            All      = Vertex | Fragment | Compute
        };
    }

    using GPUShaderStageFlags = uint32_t;

    struct GPUClearValue
    {
        struct ColorClearValue
        {
            float r, g, b, a;
        };

        struct DepthClearValue
        {
            float depth;
            uint32_t stencil;
        };

        union
        {
            ColorClearValue color;
            DepthClearValue depth_stencil;
        };

        static GPUClearValue Color(float r = 0.0f, float g = 0.0f, float b = 0.0f, float a = 1.0f);
        static GPUClearValue Depth(float depth = 0.0f, uint32_t stencil = 0);
    };

#if RK_PLATFORM_WINDOWS
    struct GPUWindowPlatform
    {
        HWND hwnd = nullptr;
    };
#elif RK_PLATFORM_LINUX
    struct GPUWindowPlatform
    {
        void* display = nullptr;
        uint64_t window = 0;
    };
#endif

    struct GPUAdapter final
    {
        char device_name[256] = {};
        GPUAdapterVendor vendor = GPUAdapterVendor::Unknown;
        uint32_t device_id = 0;

        float timestamp_period = 0;
        uint32_t timestamp_valid_bits = 0;

        uint32_t max_texture_dimension_2d = 0;
        uint32_t max_texture_dimension_3d = 0;
        uint32_t max_texture_array_layers = 0;
        uint32_t max_color_attachments = 0;
        uint32_t max_bind_groups = 0;
        uint32_t max_bind_group_entries = 0;
        uint32_t max_push_constant_size = 0;
        uint32_t max_compute_workgroup_size[3] = {};
        uint32_t max_compute_workgroup_count[3] = {};
        uint32_t max_sampled_textures = 0;
        uint32_t max_storage_textures = 0;
        uint32_t max_uniform_buffers = 0;
        uint32_t max_samplers = 0;

        uint8_t bindless_support : 1 = false;
        uint8_t mesh_shader_support : 1 = false;
        uint8_t raytracing_support : 1 = false;
        uint8_t multiview_support : 1 = false;
        uint8_t indirect_draw_support : 1 = false;
        uint8_t timestamp_query_support : 1 = false;
        uint8_t graphics_queue : 1 = false;
        uint8_t compute_queue : 1 = false;
        uint8_t transfer_queue : 1 = false;
    };

    struct GPUColorAttachment
    {
        GPUTexture* texture = nullptr;
        GPUClearValue clear_value = {};
        GPULoadOp load_op = GPULoadOp::Load;
        GPUStoreOp store_op = GPUStoreOp::Store;
        uint32_t mip = 0;
        uint32_t layer = 0;

        static GPUColorAttachment MakeColorAttachment(GPUTexture* texture, GPULoadOp load_op = GPULoadOp::Load, GPUStoreOp store_op = GPUStoreOp::Store, GPUClearValue clear_value = {}, uint32_t mip = 0, uint32_t layer = 0);
    };

    struct GPUDepthAttachment
    {
        GPUTexture* texture = nullptr;
        GPUClearValue clear_value = {};
        GPULoadOp load_op = GPULoadOp::Load;
        GPUStoreOp store_op = GPUStoreOp::Store;
        uint32_t mip = 0;
        uint32_t layer = 0;

        static GPUDepthAttachment MakeDepthAttachment(GPUTexture* texture, GPULoadOp load_op = GPULoadOp::Load, GPUStoreOp store_op = GPUStoreOp::Store, GPUClearValue clear_value = {}, uint32_t mip = 0, uint32_t layer = 0);
    };

    struct GPURenderPass
    {
        const GPUColorAttachment* color_attachments[8] = {};
        uint32_t color_attachment_count = 0;
        const GPUDepthAttachment* depth_attachment = nullptr;
        uint32_t render_width = 0;
        uint32_t render_height = 0;

        static GPURenderPass MakeRenderPass(const GPUColorAttachment* color, uint32_t width, uint32_t height, const GPUDepthAttachment* depth = nullptr);
    };

    struct GPUBufferBarrier
    {
        GPUBuffer* buffer = nullptr;
        GPUAccessType src_access = GPUAccessType::Undefined;
        GPUAccessType dst_access = GPUAccessType::Undefined;
        GPUQueueType src_queue = GPUQueueType::None;
        GPUQueueType dst_queue = GPUQueueType::None;

        static GPUBufferBarrier MakeBufferBarrier(GPUBuffer* buffer, GPUAccessType src_access, GPUAccessType dst_access, GPUQueueType src_queue = GPUQueueType::None, GPUQueueType dst_queue = GPUQueueType::None);
    };

    struct GPUTextureBarrier
    {
        GPUTexture* texture = nullptr;
        GPUTextureLayout old_layout = GPUTextureLayout::Undefined;
        GPUTextureLayout new_layout = GPUTextureLayout::Undefined;
        GPUQueueType src_queue = GPUQueueType::None;
        GPUQueueType dst_queue = GPUQueueType::None;
        uint32_t base_mip = 0;
        uint32_t mip_count = 0;
        uint32_t base_layer = 0;
        uint32_t layer_count = 0;

        static GPUTextureBarrier MakeTextureBarrier(GPUTexture* texture, GPUTextureLayout old_layout, GPUTextureLayout new_layout, GPUQueueType src_queue = GPUQueueType::None, GPUQueueType dst_queue = GPUQueueType::None, uint32_t base_mip = 0, uint32_t mip_count = 0, uint32_t base_layer = 0, uint32_t layer_count = 0);
    };

    struct GPUSemaphoreSubmit
    {
        GPUSemaphore* semaphore = nullptr;
        uint64_t value = 0;
        GPUPipelineStageFlags stage = GPUPipelineStageFlag::AllCommands;

        static GPUSemaphoreSubmit MakeSemaphoreSubmit(GPUSemaphore* semaphore, uint64_t value, GPUPipelineStageFlags stage = GPUPipelineStageFlag::AllCommands);
    };

    struct GPUSubmitInfo
    {
        GPUCommandList* const* command_lists = nullptr;
        uint32_t command_list_count = 0;
        const GPUSemaphoreSubmit* waits = nullptr;
        uint32_t wait_count = 0;
        const GPUSemaphoreSubmit* signals = nullptr;
        uint32_t signal_count = 0;
        GPUSwapchain* swapchain = nullptr;

        static GPUSubmitInfo MakeSubmitInfo(GPUCommandList* const* command_lists, uint32_t command_list_count, const GPUSemaphoreSubmit* waits = nullptr, uint32_t wait_count = 0, const GPUSemaphoreSubmit* signals = nullptr, uint32_t signal_count = 0, GPUSwapchain* swapchain = nullptr);
    };

    struct GPUMemoryPoolDesc
    {
        GPUHeapType heap_type = GPUHeapType::Unknown;
        bool dedicated = false;

        static GPUMemoryPoolDesc Blocks(GPUHeapType heap_type);
        static GPUMemoryPoolDesc Dedicated(GPUHeapType heap_type);
    };

    struct GPUBufferDesc
    {
        uint64_t size = 0;
        GPUHeapType heap_type = GPUHeapType::Unknown;
        GPUBufferFlags flags = GPUBufferFlag::None;
        GPUMemoryPool* pool = nullptr;

        static GPUBufferDesc DefaultBuffer(uint64_t size, GPUBufferFlags flags = GPUBufferFlag::None);
        static GPUBufferDesc UploadBuffer(uint64_t size, GPUBufferFlags flags = GPUBufferFlag::None);
        static GPUBufferDesc ReadbackBuffer(uint64_t size, GPUBufferFlags flags = GPUBufferFlag::None);
        static GPUBufferDesc VertexBuffer(uint64_t size);
        static GPUBufferDesc IndexBuffer(uint64_t size);
        static GPUBufferDesc StorageBuffer(uint64_t size);
        static GPUBufferDesc UniformBuffer(uint64_t size);
        static GPUBufferDesc IndirectBuffer(uint64_t size);
    };

    enum class GPUAccelerationStructureType
    {
        BottomLevel,
        TopLevel
    };

    struct GPUAccelerationStructureTriangles
    {
        GPUBuffer* vertex_buffer = nullptr;
        uint64_t vertex_offset = 0;
        GPUFormat vertex_format = GPUFormat::Unknown;
        uint32_t vertex_stride = 0;
        uint32_t vertex_count = 0;

        GPUBuffer* index_buffer = nullptr;
        uint64_t index_offset = 0;
        uint32_t index_count = 0;
    };

    struct GPUAccelerationStructureInstance
    {
        float transform[3][4] = {};
        uint32_t custom_index = 0;
        const GPUAccelerationStructure* blas = nullptr;
    };

    constexpr uint32_t ALL_MIPS = UINT32_MAX;
    constexpr uint32_t ACCELERATION_STRUCTURE_INSTANCE_SIZE = 64;
    constexpr uint32_t ACCELERATION_STRUCTURE_SCRATCH_ALIGNMENT = 256;

    struct GPUAccelerationStructureSizes
    {
        uint64_t structure_size = 0;
        uint64_t scratch_size = 0;
    };

    struct GPUTextureCopyFootprint
    {
        uint64_t size = 0;
        uint64_t row_size = 0;
        uint64_t row_pitch = 0;
        uint64_t slice_pitch = 0;
        uint32_t row_count = 0;
        uint32_t offset_alignment = 1;
    };

    struct GPUTextureDesc
    {
        GPUFormat format = GPUFormat::Unknown;
        GPUTextureFlags flags = GPUTextureFlag::None;
        GPUTextureDimension dimension = GPUTextureDimension::Unknown;
        const GPUClearValue* clear_value = nullptr;
        uint32_t width = 1;
        uint32_t height = 1;
        uint32_t depth = 1;
        uint32_t mip_level_count = 1;
        uint32_t layer_count = 1;
        uint32_t sample_count = 1;
        GPUMemoryPool* pool = nullptr;

        static GPUTextureDesc Texture1D(GPUFormat format, uint32_t width, GPUTextureFlags flags = GPUTextureFlag::SRV, uint32_t mip_level_count = 1);
        static GPUTextureDesc Texture2D(GPUFormat format, uint32_t width, uint32_t height, GPUTextureFlags flags = GPUTextureFlag::SRV, uint32_t mip_level_count = 1, uint32_t sample_count = 1);
        static GPUTextureDesc Texture3D(GPUFormat format, uint32_t width, uint32_t height, uint32_t depth, GPUTextureFlags flags = GPUTextureFlag::SRV, uint32_t mip_level_count = 1);
        static GPUTextureDesc TextureCube(GPUFormat format, uint32_t size, GPUTextureFlags flags = GPUTextureFlag::SRV, uint32_t mip_level_count = 1);
        static GPUTextureDesc Texture2DArray(GPUFormat format, uint32_t width, uint32_t height, uint32_t layer_count, GPUTextureFlags flags = GPUTextureFlag::SRV, uint32_t mip_level_count = 1);
        static GPUTextureDesc RenderTarget(GPUFormat format, uint32_t width, uint32_t height, uint32_t sample_count = 1);
        static GPUTextureDesc DepthTarget(GPUFormat format, uint32_t width, uint32_t height, uint32_t sample_count = 1);
    };

    struct GPUSamplerDesc
    {
        GPUFilter minFilter = GPUFilter::Nearest;
        GPUFilter magFilter = GPUFilter::Nearest;
        GPUFilter mipFilter = GPUFilter::Nearest;

        GPUSamplerAddressMode addressU = GPUSamplerAddressMode::Repeat;
        GPUSamplerAddressMode addressV = GPUSamplerAddressMode::Repeat;
        GPUSamplerAddressMode addressW = GPUSamplerAddressMode::Repeat;

        float mipLodBias = 0.0f;
        float minLod = 0.0f;
        float maxLod = 0.0f;
        float maxAnisotropy = 1.0f;

        GPUCompareOp compareOp = GPUCompareOp::Never;
        GPUBorderColor borderColor = GPUBorderColor::TransparentBlack;
        GPUSamplerReductionMode reductionMode = GPUSamplerReductionMode::WeightedAverage;

        uint8_t anisotropyEnable : 1 = false;
        uint8_t compareEnable : 1 = false;

        static GPUSamplerDesc PointClamp();
        static GPUSamplerDesc LinearClamp();
        static GPUSamplerDesc LinearRepeat();
        static GPUSamplerDesc LinearClampMin();
    };

    struct GPUColorBlend
    {
        GPUBlendFactor src_blend_factor_color = GPUBlendFactor::One;
        GPUBlendFactor dst_blend_factor_color = GPUBlendFactor::Zero;
        GPUBlendOp blend_op_color = GPUBlendOp::Add;

        GPUBlendFactor src_blend_factor_alpha = GPUBlendFactor::One;
        GPUBlendFactor dst_blend_factor_alpha = GPUBlendFactor::Zero;
        GPUBlendOp blend_op_alpha = GPUBlendOp::Add;

        bool blend_enable = false;
    };

    struct GPUGraphicsPipelineDesc
    {
        const GPUShader* vertex_shader = nullptr;
        const GPUShader* fragment_shader = nullptr;

        GPUPrimitiveTopology topology = GPUPrimitiveTopology::TriangleList;
        GPUCullMode cull_mode = GPUCullMode::Back;
        GPUFrontFace front_face = GPUFrontFace::CounterClockwise;
        GPUPolygonMode polygon_mode = GPUPolygonMode::Fill;

        GPUFormat color_formats[8] = {};
        uint32_t color_format_count = 0;

        GPUFormat depth_format = GPUFormat::Unknown;
        GPUCompareOp depth_compare_op = GPUCompareOp::Less;

        GPUColorBlend color_blends[8] = {};

        uint8_t depth_test_enable : 1 = false;
        uint8_t depth_write_enable : 1 = false;

        static GPUGraphicsPipelineDesc MakeGraphicsPipelineDesc(const GPUShader* vertex_shader, const GPUShader* fragment_shader, GPUFormat color_format, GPUFormat depth_format = GPUFormat::Unknown);
    };

    struct GPUComputePipelineDesc
    {
        const GPUShader* compute_shader = nullptr;

        static GPUComputePipelineDesc MakeComputePipelineDesc(const GPUShader* compute_shader);
    };

    struct GPUSwapchainDesc
    {
        GPUWindowPlatform window_platform;
        uint32_t backbuffer_width = 0;
        uint32_t backbuffer_height = 0;
        GPUFormat backbuffer_format = GPUFormat::Unknown;
        uint32_t backbuffer_count = 3;
        uint32_t max_frames_in_flight = 3;
        GPUPresentMode present_mode = GPUPresentMode::FIFO;

        static GPUSwapchainDesc MakeSwapchainDesc(uint32_t width, uint32_t height, GPUFormat format, uint32_t backbuffer_count = 3, GPUPresentMode present_mode = GPUPresentMode::FIFO, GPUWindowPlatform window_platform = {});
    };

    struct GPUShaderDesc
    {
        const void* bytecode = nullptr;
        uint64_t bytecode_size = 0;
        GPUShaderStageFlag::Bits stage_flag = GPUShaderStageFlag::None;

        static GPUShaderDesc MakeShaderDesc(const void* bytecode, uint64_t bytecode_size, GPUShaderStageFlag::Bits stage_flag);
    };

    uint32_t GetFormatBytesPerPixel(GPUFormat format);
    GPUTextureCopyFootprint GetTightlyPackedTextureCopyFootprint(const GPUTextureDesc& desc, uint32_t mip, uint32_t layer);
    const char* LexToString(GPUAdapterVendor adapter_vendor);
}
