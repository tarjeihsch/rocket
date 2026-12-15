#include "Common/RHI.h"

#include <algorithm>
#include <cfloat>
#include <numeric>
#include <stdexcept>

#if RK_RHI_VULKAN
    #include "Vulkan/VulkanRHIModule.h"
#endif

static RHI::IRHI* s_rhi = nullptr;
static RHI::GPUDriver g_driver = RHI::GPUDriver::Unknown;

namespace RHI
{
    GPUClearValue GPUClearValue::Color(float r, float g, float b, float a)
    {
        GPUClearValue value = {};
        value.color = { r, g, b, a };
        return value;
    }

    GPUClearValue GPUClearValue::Depth(float depth, uint32_t stencil)
    {
        GPUClearValue value = {};
        value.depth_stencil = { depth, stencil };
        return value;
    }

    GPUColorAttachment GPUColorAttachment::MakeColorAttachment(GPUTexture* texture, GPULoadOp load_op, GPUStoreOp store_op, GPUClearValue clear_value, uint32_t mip, uint32_t layer)
    {
        GPUColorAttachment attachment = {};
        attachment.texture = texture;
        attachment.clear_value = clear_value;
        attachment.load_op = load_op;
        attachment.store_op = store_op;
        attachment.mip = mip;
        attachment.layer = layer;
        return attachment;
    }

    GPUDepthAttachment GPUDepthAttachment::MakeDepthAttachment(GPUTexture* texture, GPULoadOp load_op, GPUStoreOp store_op, GPUClearValue clear_value, uint32_t mip, uint32_t layer)
    {
        GPUDepthAttachment attachment = {};
        attachment.texture = texture;
        attachment.clear_value = clear_value;
        attachment.load_op = load_op;
        attachment.store_op = store_op;
        attachment.mip = mip;
        attachment.layer = layer;
        return attachment;
    }

    GPURenderPass GPURenderPass::MakeRenderPass(const GPUColorAttachment* color, uint32_t width, uint32_t height, const GPUDepthAttachment* depth)
    {
        GPURenderPass pass = {};
        if (color != nullptr)
        {
            pass.color_attachments[0] = color;
            pass.color_attachment_count = 1;
        }
        pass.depth_attachment = depth;
        pass.render_width = width;
        pass.render_height = height;
        return pass;
    }

    GPUBufferBarrier GPUBufferBarrier::MakeBufferBarrier(GPUBuffer* buffer, GPUAccessType src_access, GPUAccessType dst_access, GPUQueueType src_queue, GPUQueueType dst_queue)
    {
        GPUBufferBarrier barrier = {};
        barrier.buffer = buffer;
        barrier.src_access = src_access;
        barrier.dst_access = dst_access;
        barrier.src_queue = src_queue;
        barrier.dst_queue = dst_queue;
        return barrier;
    }

    GPUTextureBarrier GPUTextureBarrier::MakeTextureBarrier(GPUTexture* texture, GPUTextureLayout old_layout, GPUTextureLayout new_layout, GPUQueueType src_queue, GPUQueueType dst_queue, uint32_t base_mip, uint32_t mip_count, uint32_t base_layer, uint32_t layer_count)
    {
        GPUTextureBarrier barrier = {};
        barrier.texture = texture;
        barrier.old_layout = old_layout;
        barrier.new_layout = new_layout;
        barrier.src_queue = src_queue;
        barrier.dst_queue = dst_queue;
        barrier.base_mip = base_mip;
        barrier.mip_count = mip_count;
        barrier.base_layer = base_layer;
        barrier.layer_count = layer_count;
        return barrier;
    }

    GPUSemaphoreSubmit GPUSemaphoreSubmit::MakeSemaphoreSubmit(GPUSemaphore* semaphore, uint64_t value, GPUPipelineStageFlags stage)
    {
        GPUSemaphoreSubmit submit = {};
        submit.semaphore = semaphore;
        submit.value = value;
        submit.stage = stage;
        return submit;
    }

    GPUSubmitInfo GPUSubmitInfo::MakeSubmitInfo(GPUCommandList* const* command_lists, uint32_t command_list_count, const GPUSemaphoreSubmit* waits, uint32_t wait_count, const GPUSemaphoreSubmit* signals, uint32_t signal_count, GPUSwapchain* swapchain)
    {
        GPUSubmitInfo info = {};
        info.command_lists = command_lists;
        info.command_list_count = command_list_count;
        info.waits = waits;
        info.wait_count = wait_count;
        info.signals = signals;
        info.signal_count = signal_count;
        info.swapchain = swapchain;
        return info;
    }

    GPUMemoryPoolDesc GPUMemoryPoolDesc::Blocks(GPUHeapType heap_type)
    {
        GPUMemoryPoolDesc desc = {};
        desc.heap_type = heap_type;
        desc.dedicated = false;
        return desc;
    }

    GPUMemoryPoolDesc GPUMemoryPoolDesc::Dedicated(GPUHeapType heap_type)
    {
        GPUMemoryPoolDesc desc = {};
        desc.heap_type = heap_type;
        desc.dedicated = true;
        return desc;
    }

    GPUBufferDesc GPUBufferDesc::DefaultBuffer(uint64_t size, GPUBufferFlags flags)
    {
        GPUBufferDesc desc = {};
        desc.size = size;
        desc.heap_type = GPUHeapType::Default;
        desc.flags = flags;
        return desc;
    }

    GPUBufferDesc GPUBufferDesc::UploadBuffer(uint64_t size, GPUBufferFlags flags)
    {
        GPUBufferDesc desc = {};
        desc.size = size;
        desc.heap_type = GPUHeapType::Upload;
        desc.flags = flags;
        return desc;
    }

    GPUBufferDesc GPUBufferDesc::ReadbackBuffer(uint64_t size, GPUBufferFlags flags)
    {
        GPUBufferDesc desc = {};
        desc.size = size;
        desc.heap_type = GPUHeapType::Readback;
        desc.flags = flags;
        return desc;
    }

    GPUBufferDesc GPUBufferDesc::VertexBuffer(uint64_t size)
    {
        return DefaultBuffer(size, GPUBufferFlag::Vertex);
    }

    GPUBufferDesc GPUBufferDesc::IndexBuffer(uint64_t size)
    {
        return DefaultBuffer(size, GPUBufferFlag::Index);
    }

    GPUBufferDesc GPUBufferDesc::StorageBuffer(uint64_t size)
    {
        return DefaultBuffer(size, GPUBufferFlag::Storage);
    }

    GPUBufferDesc GPUBufferDesc::UniformBuffer(uint64_t size)
    {
        return UploadBuffer(size, GPUBufferFlag::Uniform);
    }

    GPUBufferDesc GPUBufferDesc::IndirectBuffer(uint64_t size)
    {
        return DefaultBuffer(size, GPUBufferFlag::Indirect);
    }

    GPUTextureDesc GPUTextureDesc::Texture1D(GPUFormat format, uint32_t width, GPUTextureFlags flags, uint32_t mip_level_count)
    {
        GPUTextureDesc desc = {};
        desc.format = format;
        desc.flags = flags;
        desc.dimension = GPUTextureDimension::Texture1D;
        desc.width = width;
        desc.mip_level_count = mip_level_count;
        return desc;
    }

    GPUTextureDesc GPUTextureDesc::Texture2D(GPUFormat format, uint32_t width, uint32_t height, GPUTextureFlags flags, uint32_t mip_level_count, uint32_t sample_count)
    {
        GPUTextureDesc desc = {};
        desc.format = format;
        desc.flags = flags;
        desc.dimension = GPUTextureDimension::Texture2D;
        desc.width = width;
        desc.height = height;
        desc.mip_level_count = mip_level_count;
        desc.sample_count = sample_count;
        return desc;
    }

    GPUTextureDesc GPUTextureDesc::Texture3D(GPUFormat format, uint32_t width, uint32_t height, uint32_t depth, GPUTextureFlags flags, uint32_t mip_level_count)
    {
        GPUTextureDesc desc = {};
        desc.format = format;
        desc.flags = flags;
        desc.dimension = GPUTextureDimension::Texture3D;
        desc.width = width;
        desc.height = height;
        desc.depth = depth;
        desc.mip_level_count = mip_level_count;
        return desc;
    }

    GPUTextureDesc GPUTextureDesc::TextureCube(GPUFormat format, uint32_t size, GPUTextureFlags flags, uint32_t mip_level_count)
    {
        GPUTextureDesc desc = {};
        desc.format = format;
        desc.flags = flags;
        desc.dimension = GPUTextureDimension::TextureCube;
        desc.width = size;
        desc.height = size;
        desc.layer_count = 6;
        desc.mip_level_count = mip_level_count;
        return desc;
    }

    GPUTextureDesc GPUTextureDesc::Texture2DArray(GPUFormat format, uint32_t width, uint32_t height, uint32_t layer_count, GPUTextureFlags flags, uint32_t mip_level_count)
    {
        GPUTextureDesc desc = {};
        desc.format = format;
        desc.flags = flags;
        desc.dimension = GPUTextureDimension::Texture2D;
        desc.width = width;
        desc.height = height;
        desc.layer_count = layer_count;
        desc.mip_level_count = mip_level_count;
        return desc;
    }

    GPUTextureDesc GPUTextureDesc::RenderTarget(GPUFormat format, uint32_t width, uint32_t height, uint32_t sample_count)
    {
        return Texture2D(format, width, height, GPUTextureFlag::RenderTarget | GPUTextureFlag::SRV, 1, sample_count);
    }

    GPUTextureDesc GPUTextureDesc::DepthTarget(GPUFormat format, uint32_t width, uint32_t height, uint32_t sample_count)
    {
        return Texture2D(format, width, height, GPUTextureFlag::DepthTarget | GPUTextureFlag::SRV, 1, sample_count);
    }

    GPUSamplerDesc GPUSamplerDesc::PointClamp()
    {
        GPUSamplerDesc desc = {};
        desc.minFilter = GPUFilter::Nearest;
        desc.magFilter = GPUFilter::Nearest;
        desc.mipFilter = GPUFilter::Nearest;
        desc.addressU = GPUSamplerAddressMode::ClampToEdge;
        desc.addressV = GPUSamplerAddressMode::ClampToEdge;
        desc.addressW = GPUSamplerAddressMode::ClampToEdge;
        desc.maxLod = FLT_MAX;
        return desc;
    }

    GPUSamplerDesc GPUSamplerDesc::LinearClamp()
    {
        GPUSamplerDesc desc = {};
        desc.minFilter = GPUFilter::Linear;
        desc.magFilter = GPUFilter::Linear;
        desc.mipFilter = GPUFilter::Linear;
        desc.addressU = GPUSamplerAddressMode::ClampToEdge;
        desc.addressV = GPUSamplerAddressMode::ClampToEdge;
        desc.addressW = GPUSamplerAddressMode::ClampToEdge;
        desc.maxLod = FLT_MAX;
        return desc;
    }

    GPUSamplerDesc GPUSamplerDesc::LinearRepeat()
    {
        GPUSamplerDesc desc = {};
        desc.minFilter = GPUFilter::Linear;
        desc.magFilter = GPUFilter::Linear;
        desc.mipFilter = GPUFilter::Linear;
        desc.addressU = GPUSamplerAddressMode::Repeat;
        desc.addressV = GPUSamplerAddressMode::Repeat;
        desc.addressW = GPUSamplerAddressMode::Repeat;
        desc.maxLod = FLT_MAX;
        return desc;
    }

    GPUSamplerDesc GPUSamplerDesc::LinearClampMin()
    {
        GPUSamplerDesc desc = LinearClamp();
        desc.reductionMode = GPUSamplerReductionMode::Min;
        return desc;
    }

    GPUGraphicsPipelineDesc GPUGraphicsPipelineDesc::MakeGraphicsPipelineDesc(const GPUShader* vertex_shader, const GPUShader* fragment_shader, GPUFormat color_format, GPUFormat depth_format)
    {
        GPUGraphicsPipelineDesc desc = {};
        desc.vertex_shader = vertex_shader;
        desc.fragment_shader = fragment_shader;
        if (color_format != GPUFormat::Unknown)
        {
            desc.color_formats[0] = color_format;
            desc.color_format_count = 1;
        }
        desc.depth_format = depth_format;
        desc.depth_test_enable = depth_format != GPUFormat::Unknown;
        desc.depth_write_enable = depth_format != GPUFormat::Unknown;
        return desc;
    }

    GPUComputePipelineDesc GPUComputePipelineDesc::MakeComputePipelineDesc(const GPUShader* compute_shader)
    {
        GPUComputePipelineDesc desc = {};
        desc.compute_shader = compute_shader;
        return desc;
    }

    GPUSwapchainDesc GPUSwapchainDesc::MakeSwapchainDesc(uint32_t width, uint32_t height, GPUFormat format, uint32_t backbuffer_count, GPUPresentMode present_mode, GPUWindowPlatform window_platform)
    {
        GPUSwapchainDesc desc = {};
        desc.window_platform = window_platform;
        desc.backbuffer_width = width;
        desc.backbuffer_height = height;
        desc.backbuffer_format = format;
        desc.backbuffer_count = backbuffer_count;
        desc.present_mode = present_mode;
        return desc;
    }

    GPUShaderDesc GPUShaderDesc::MakeShaderDesc(const void* bytecode, uint64_t bytecode_size, GPUShaderStageFlag::Bits stage_flag)
    {
        GPUShaderDesc desc = {};
        desc.bytecode = bytecode;
        desc.bytecode_size = bytecode_size;
        desc.stage_flag = stage_flag;
        return desc;
    }

    uint32_t GetFormatBytesPerPixel(GPUFormat format)
    {
        switch (format)
        {
            case GPUFormat::D16_UNORM:          return 2;
            case GPUFormat::R16_FLOAT:          return 2;
            case GPUFormat::RGBA8_UNORM:        return 4;
            case GPUFormat::RGBA8_SRGB:         return 4;
            case GPUFormat::BGRA8_UNORM:        return 4;
            case GPUFormat::BGRA8_SRGB:         return 4;
            case GPUFormat::RG16_FLOAT:         return 4;
            case GPUFormat::R11G11B10_FLOAT:    return 4;
            case GPUFormat::R32_FLOAT:          return 4;
            case GPUFormat::R32_UINT:           return 4;
            case GPUFormat::D32_FLOAT:          return 4;
            case GPUFormat::D24_UNORM_S8:       return 4;
            case GPUFormat::D32_FLOAT_S8:       return 5;
            case GPUFormat::RG32_FLOAT:         return 8;
            case GPUFormat::RGBA16_FLOAT:       return 8;
            case GPUFormat::RGB32_FLOAT:        return 12;
            case GPUFormat::RGB32_UINT:         return 12;
            case GPUFormat::RGB32_SINT:         return 12;
            case GPUFormat::RGBA32_FLOAT:       return 16;
            case GPUFormat::RGBA32_UINT:        return 16;
            case GPUFormat::RGBA32_SINT:        return 16;
            default:                            return 0;
        }
    }

    GPUTextureCopyFootprint GetTightlyPackedTextureCopyFootprint(const GPUTextureDesc& desc, uint32_t mip, uint32_t layer)
    {
        if (!desc.width || !desc.height || !desc.depth || mip >= desc.mip_level_count || mip >= 32 ||
            layer >= desc.layer_count || desc.sample_count != 1 ||
            desc.format == GPUFormat::D16_UNORM || desc.format == GPUFormat::D32_FLOAT ||
            desc.format == GPUFormat::D24_UNORM_S8 || desc.format == GPUFormat::D32_FLOAT_S8)
        {
            throw std::invalid_argument("Invalid texture subresource for a copy footprint");
        }

        const bool compressed = desc.format == GPUFormat::BC5_UNORM ||
            desc.format == GPUFormat::BC7_UNORM || desc.format == GPUFormat::BC7_SRGB;
        const uint32_t block_size = compressed ? 16u : GetFormatBytesPerPixel(desc.format);
        if (!block_size)
        {
            throw std::invalid_argument("Texture copy format is required");
        }

        const uint32_t width = Math::Max(1u, static_cast<uint32_t>(desc.width >> mip));
        const uint32_t height = Math::Max(1u, static_cast<uint32_t>(desc.height >> mip));

        GPUTextureCopyFootprint footprint = {};
        footprint.row_size = compressed
            ? static_cast<uint64_t>((width + 3u) / 4u) * 16ull
            : static_cast<uint64_t>(width) * GetFormatBytesPerPixel(desc.format);
        footprint.row_pitch = footprint.row_size;
        footprint.row_count = compressed ? (height + 3u) / 4u : height;
        footprint.slice_pitch = footprint.row_pitch * footprint.row_count;
        footprint.size = footprint.slice_pitch * Math::Max(1u, static_cast<uint32_t>(desc.depth >> mip));
        footprint.offset_alignment = std::lcm(4u, block_size);
        return footprint;
    }

    const char* LexToString(GPUAdapterVendor adapter_vendor)
    {
        switch (adapter_vendor)
        {
            case GPUAdapterVendor::AMD:         return "AMD";
            case GPUAdapterVendor::APPLE:       return "Apple";
            case GPUAdapterVendor::NVIDIA:      return "Nvidia";
            case GPUAdapterVendor::INTEL:       return "Intel";
            default:                            return "Unknown vendor";
        }
    }

    GPUTextureCopyFootprint IRHI::GetTextureCopyFootprint(const GPUTextureDesc& desc, uint32_t mip, uint32_t layer) const
    {
        return GetTightlyPackedTextureCopyFootprint(desc, mip, layer);
    }

    GPUPresentMode GetPresentMode(EVSyncMode mode)
    {
        switch (static_cast<uint8_t>(mode))
        {
            case 0:  return GPUPresentMode::Immediate;
            case 1:  return GPUPresentMode::FIFO;
            case 2:  return GPUPresentMode::FIFOAdaptive;
            default: return GPUPresentMode::FIFO;
        }
    }

    IRHI* GetRHI()
    {
        return s_rhi;
    }

    void SetRHI(IRHI* rhi)
    {
        s_rhi = rhi;
    }

    bool IsDriverAvailable(GPUDriver driver)
    {
        switch (driver)
        {
#if RK_RHI_VULKAN
            case GPUDriver::Vulkan: return true;
#endif
            default: return false;
        }
    }

    GPUDriver GetDriver()
    {
        return g_driver;
    }

    void Initialize(GPUDriver driver)
    {
        if (!IsDriverAvailable(driver))
        {
            throw std::invalid_argument("Requested RHI backend was not built");
        }

        Shutdown();

        switch (driver)
        {
#if RK_RHI_VULKAN
            case GPUDriver::Vulkan: s_rhi = ::CreateVulkanRHI(); break;
#endif
            default: break;
        }
        g_driver = driver;
    }

    void Shutdown()
    {
        if (s_rhi)
        {
            s_rhi->WaitIdle();
            delete s_rhi;
            s_rhi = nullptr;
        }
        g_driver = GPUDriver::Unknown;
    }
}
