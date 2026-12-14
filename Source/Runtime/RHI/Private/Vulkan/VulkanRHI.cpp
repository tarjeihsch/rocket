#if RK_RHI_VULKAN

#include "VulkanRHI.h"

#include "Application.h"
#include "Common/RHI.h"
#include "VulkanRHITypes.h"
#include "VulkanRHIModule.h"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <unordered_set>
#include <vector>

#include <Assertion.h>
#include <CommandLine.h>
#include <Log.h>

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
    #include <vulkan/vulkan_win32.h>
#endif

#if defined(__linux__)
    #include <X11/Xlib.h>
    #include <vulkan/vulkan_xlib.h>
#endif

#ifndef VULKAN_VALIDATION_LAYER
#define VULKAN_VALIDATION_LAYER 0
#endif

#ifndef VULKAN_RAYTRACING
#define VULKAN_RAYTRACING 0
#endif

RHI::IRHI* CreateVulkanRHI()
{
    return new RHI::VulkanRHI();
}

namespace RHI
{
#if defined(_WIN32)
    static VkResult CreateSurfaceWin32(VkInstance instance, VkSurfaceKHR* surface, HWND hwnd, HINSTANCE window)
    {
        VkWin32SurfaceCreateInfoKHR surface_info = {};
        surface_info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
        surface_info.hwnd = hwnd;
        surface_info.hinstance = window != nullptr ? window : GetModuleHandle(nullptr);

        auto fun = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vkGetInstanceProcAddr(instance, "vkCreateWin32SurfaceKHR"));
        return fun(instance, &surface_info, nullptr, surface);
    }
#endif

#if defined(__linux__)
    static VkResult CreateSurfaceX11(VkInstance instance, VkSurfaceKHR* surface, void* display, void* window)
    {
        VkXlibSurfaceCreateInfoKHR info = {};
        info.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
        info.dpy = reinterpret_cast<Display*>(display);
        info.window = reinterpret_cast<Window>(window);

        auto fun = reinterpret_cast<PFN_vkCreateXlibSurfaceKHR>(vkGetInstanceProcAddr(instance, "vkCreateXlibSurfaceKHR"));
        return fun(instance, &info, nullptr, surface);
    }
#endif

    static constexpr uint32_t MAX_SHADER_BINDINGS = 4U;
    static constexpr uint32_t MAX_SHADER_RESOURCE_ACCELERATION_STRUCTURES = 8U;

    static constexpr uint32_t BINDING_SAMPLED_IMAGES = 0U;
    static constexpr uint32_t BINDING_STORAGE_IMAGES = 1U;
    static constexpr uint32_t BINDING_SAMPLERS = 2U;
    static constexpr uint32_t BINDING_ACCELERATION_STRUCTURES = 3U;

#if VULKAN_VALIDATION_LAYER
    static VkDebugUtilsMessengerEXT g_debug_messenger = VK_NULL_HANDLE;
#endif

    static VkInstance g_instance = VK_NULL_HANDLE;
    static VkPhysicalDevice g_physical_device = VK_NULL_HANDLE;
    static VkDevice g_logical_device = VK_NULL_HANDLE;
    static VmaAllocator g_memory_allocator = nullptr;

    static uint32_t g_graphics_family = UINT32_MAX;
    static uint32_t g_compute_family = UINT32_MAX;
    static uint32_t g_transfer_family = UINT32_MAX;

    static VkQueue g_graphics_queue = VK_NULL_HANDLE;
    static VkQueue g_compute_queue = VK_NULL_HANDLE;
    static VkQueue g_transfer_queue = VK_NULL_HANDLE;

    static VkPipelineLayout g_pipeline_layout = VK_NULL_HANDLE;
    static VkDescriptorSetLayout g_descriptor_set_layout = VK_NULL_HANDLE;
    static VkDescriptorSet g_descriptor_set = VK_NULL_HANDLE;
    static VkDescriptorPool g_descriptor_pool = VK_NULL_HANDLE;

    static GPUAdapter g_adapter = {};

#if VULKAN_VALIDATION_LAYER
    static VKAPI_ATTR VkBool32 VKAPI_CALL ExecDebugCallback(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* callback_data, void*)
    {
        if (severity < VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        {
            return VK_FALSE;
        }

        printf("[Vulkan] %s\n", callback_data->pMessage);
        return VK_FALSE;
    }
#endif

    static void SetDebugNameInternal(VkObjectType type, uint64_t handle, const char* debug_name)
    {
        if (debug_name == nullptr || handle == 0 || RHI::vkSetDebugUtilsObjectNameEXT == nullptr)
        {
            return;
        }

        VkDebugUtilsObjectNameInfoEXT debug_info = {};
        debug_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
        debug_info.objectType = type;
        debug_info.objectHandle = handle;
        debug_info.pObjectName = debug_name;
        RHI::vkSetDebugUtilsObjectNameEXT(g_logical_device, &debug_info);
    }

    static uint32_t GetQueueFamily(GPUQueueType queue)
    {
        switch (queue)
        {
            case GPUQueueType::Graphics: return g_graphics_family;
            case GPUQueueType::Compute:  return g_compute_family;
            case GPUQueueType::Transfer: return g_transfer_family;
            default:                     return VK_QUEUE_FAMILY_IGNORED;
        }
    }

    static bool GetQueueTransferInfo(GPUQueueType queue, GPUQueueType src_queue, GPUQueueType dst_queue, VkAccessFlags2& src_access, VkPipelineStageFlags2& dst_stage, VkAccessFlags2& dst_access)
    {
        if (src_queue == dst_queue)
        {
            return true;
        }

        if (GetQueueFamily(src_queue) == GetQueueFamily(dst_queue))
        {
            return queue == src_queue;
        }

        if (queue == src_queue)
        {
            dst_stage = VK_PIPELINE_STAGE_2_NONE;
            dst_access = VK_ACCESS_2_NONE;
        }
        else
        {
            src_access = VK_ACCESS_2_NONE;
        }

        return true;
    }

    static void VKAPI_PTR LogDeviceMemoryAllocation(VmaAllocator, uint32_t memory_type, VkDeviceMemory, VkDeviceSize size, void*)
    {
        Log::Printf("[RHI] Allocated %llu bytes (%.2f MB) of memory type %u\n", static_cast<unsigned long long>(size), size / (1024.0 * 1024.0), memory_type);
    }

    static VmaAllocationCreateFlags GetAllocationFlags(GPUHeapType heap_type)
    {
        switch (heap_type)
        {
            case GPUHeapType::Upload:   return VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            case GPUHeapType::Readback: return VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
            default:                    return 0;
        }
    }

    static void SetMemoryPool(VmaAllocationCreateInfo& memory_allocation_info, const GPUMemoryPool* pool)
    {
        if (pool == nullptr)
        {
            return;
        }

        const VulkanGPUMemoryPool* memory_pool = static_cast<const VulkanGPUMemoryPool*>(pool);
        memory_allocation_info.pool = memory_pool->pool;

        if (memory_pool->dedicated)
        {
            memory_allocation_info.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        }
    }

    static VulkanGPUTexture* CreateVulkanTexture(const GPUTextureDesc& texture_desc)
    {
        VulkanGPUTexture* texture = new VulkanGPUTexture();

        const VkFormat format = GetVkFormat(texture_desc.format);
        VkImageUsageFlags image_usage_flags = 0;
        VkImageType texture_type = VK_IMAGE_TYPE_2D;
        VkImageViewType view_type = VK_IMAGE_VIEW_TYPE_2D;
        VkImageCreateFlags texture_flags = 0;

        if (texture_desc.flags & GPUTextureFlag::RenderTarget) image_usage_flags |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (texture_desc.flags & GPUTextureFlag::DepthTarget)  image_usage_flags |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        if (texture_desc.flags & GPUTextureFlag::SRV)          image_usage_flags |= VK_IMAGE_USAGE_SAMPLED_BIT;
        if (texture_desc.flags & GPUTextureFlag::UAV)          image_usage_flags |= VK_IMAGE_USAGE_STORAGE_BIT;
        if (texture_desc.flags & GPUTextureFlag::TransferSrc)  image_usage_flags |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        if (texture_desc.flags & GPUTextureFlag::TransferDst)  image_usage_flags |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;

        switch (texture_desc.dimension)
        {
            case GPUTextureDimension::Texture1D:
                texture_type = VK_IMAGE_TYPE_1D;
                view_type = texture_desc.layer_count > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D;
                break;
            case GPUTextureDimension::Texture2D:
                texture_type = VK_IMAGE_TYPE_2D;
                view_type = texture_desc.layer_count > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
                break;
            case GPUTextureDimension::Texture3D:
                texture_type = VK_IMAGE_TYPE_3D;
                view_type = VK_IMAGE_VIEW_TYPE_3D;
                break;
            case GPUTextureDimension::TextureCube:
                texture_type = VK_IMAGE_TYPE_2D;
                view_type = VK_IMAGE_VIEW_TYPE_CUBE;
                texture_flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
                break;
            default:
                break;
        }

        const uint32_t mip_count = std::max(1u, texture_desc.mip_level_count);
        const uint32_t layer_count = std::max(1u, texture_desc.layer_count);

        VkImageCreateInfo texture_create_info = {};
        texture_create_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        texture_create_info.format = format;
        texture_create_info.extent = { texture_desc.width, texture_desc.height, std::max(1u, texture_desc.depth) };
        texture_create_info.mipLevels = mip_count;
        texture_create_info.arrayLayers = layer_count;
        texture_create_info.samples = static_cast<VkSampleCountFlagBits>(std::max(1u, texture_desc.sample_count));
        texture_create_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        texture_create_info.usage = image_usage_flags;
        texture_create_info.imageType = texture_type;
        texture_create_info.flags = texture_flags;

        VmaAllocationCreateInfo memory_allocation_info = {};
        memory_allocation_info.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
        memory_allocation_info.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;

        VmaAllocationInfo allocation_info = {};
        VkResult result = vmaCreateImage(g_memory_allocator, &texture_create_info, &memory_allocation_info, &texture->texture, &texture->allocation, &allocation_info);
        ensure(result == VK_SUCCESS);

        texture->size = allocation_info.size;
        texture->mip_level_count = mip_count;
        texture->layer_count = layer_count;
        texture->aspect_mask = (texture_desc.flags & GPUTextureFlag::DepthTarget) != 0 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

        const VkImageViewType slice_view_type = (texture_desc.dimension == GPUTextureDimension::Texture1D) ? VK_IMAGE_VIEW_TYPE_1D : VK_IMAGE_VIEW_TYPE_2D;

        if (texture_desc.flags & GPUTextureFlag::RenderTarget)
        {
            texture->rtvs.resize(static_cast<size_t>(mip_count) * layer_count, VK_NULL_HANDLE);
            for (uint32_t layer = 0; layer < layer_count; ++layer)
            {
                for (uint32_t mip = 0; mip < mip_count; ++mip)
                {
                    VkImageViewCreateInfo view_info = {};
                    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                    view_info.image = texture->texture;
                    view_info.viewType = slice_view_type;
                    view_info.format = format;
                    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                    view_info.subresourceRange.baseMipLevel = mip;
                    view_info.subresourceRange.levelCount = 1;
                    view_info.subresourceRange.baseArrayLayer = layer;
                    view_info.subresourceRange.layerCount = 1;
                    result = RHI::vkCreateImageView(g_logical_device, &view_info, nullptr, &texture->rtvs[static_cast<size_t>(layer) * mip_count + mip]);
                    ensure(result == VK_SUCCESS);
                }
            }
        }

        if (texture_desc.flags & GPUTextureFlag::DepthTarget)
        {
            texture->dsvs.resize(static_cast<size_t>(mip_count) * layer_count, VK_NULL_HANDLE);
            for (uint32_t layer = 0; layer < layer_count; ++layer)
            {
                for (uint32_t mip = 0; mip < mip_count; ++mip)
                {
                    VkImageViewCreateInfo view_info = {};
                    view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                    view_info.image = texture->texture;
                    view_info.viewType = slice_view_type;
                    view_info.format = format;
                    view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
                    view_info.subresourceRange.baseMipLevel = mip;
                    view_info.subresourceRange.levelCount = 1;
                    view_info.subresourceRange.baseArrayLayer = layer;
                    view_info.subresourceRange.layerCount = 1;
                    result = RHI::vkCreateImageView(g_logical_device, &view_info, nullptr, &texture->dsvs[static_cast<size_t>(layer) * mip_count + mip]);
                    ensure(result == VK_SUCCESS);
                }
            }
        }

        if (texture_desc.flags & GPUTextureFlag::SRV)
        {
            texture->srvs.resize(static_cast<size_t>(mip_count) + 1, VK_NULL_HANDLE);
            for (uint32_t i = 0; i <= mip_count; ++i)
            {
                VkImageViewCreateInfo view_info = {};
                view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                view_info.image = texture->texture;
                view_info.viewType = view_type;
                view_info.format = format;
                view_info.subresourceRange.aspectMask = texture->aspect_mask;
                view_info.subresourceRange.baseMipLevel = (i == 0) ? 0 : i - 1;
                view_info.subresourceRange.levelCount = (i == 0) ? mip_count : 1;
                view_info.subresourceRange.baseArrayLayer = 0;
                view_info.subresourceRange.layerCount = layer_count;
                result = RHI::vkCreateImageView(g_logical_device, &view_info, nullptr, &texture->srvs[i]);
                ensure(result == VK_SUCCESS);
            }
        }

        if (texture_desc.flags & GPUTextureFlag::UAV)
        {
            texture->uavs.resize(mip_count, VK_NULL_HANDLE);
            for (uint32_t mip = 0; mip < mip_count; ++mip)
            {
                VkImageViewCreateInfo view_info = {};
                view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
                view_info.image = texture->texture;
                view_info.viewType = view_type;
                view_info.format = format;
                view_info.subresourceRange.aspectMask = texture->aspect_mask;
                view_info.subresourceRange.baseMipLevel = mip;
                view_info.subresourceRange.levelCount = 1;
                view_info.subresourceRange.baseArrayLayer = 0;
                view_info.subresourceRange.layerCount = layer_count;
                result = RHI::vkCreateImageView(g_logical_device, &view_info, nullptr, &texture->uavs[mip]);
                ensure(result == VK_SUCCESS);
            }
        }

        return texture;
    }

    static VkPresentModeKHR ResolvePresentMode(VkSurfaceKHR surface, GPUPresentMode mode)
    {
        uint32_t present_mode_count = 0;
        RHI::vkGetPhysicalDeviceSurfacePresentModesKHR(g_physical_device, surface, &present_mode_count, nullptr);

        std::vector<VkPresentModeKHR> available_present_modes(present_mode_count);
        RHI::vkGetPhysicalDeviceSurfacePresentModesKHR(g_physical_device, surface, &present_mode_count, available_present_modes.data());

        const VkPresentModeKHR desired_mode = GetNativePresentMode(mode);
        const bool supported = std::find(available_present_modes.begin(), available_present_modes.end(), desired_mode) != available_present_modes.end();
        return supported ? desired_mode : VK_PRESENT_MODE_FIFO_KHR;
    }

    VulkanGPUBuffer::~VulkanGPUBuffer()
    {
        if (buffer != VK_NULL_HANDLE)
        {
            vmaDestroyBuffer(g_memory_allocator, buffer, allocation);
        }
    }

    void VulkanGPUBuffer::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_BUFFER, reinterpret_cast<uint64_t>(buffer), debug_name);
    }

    uint64_t VulkanGPUBuffer::GetVirtualAddress() const
    {
        return virtual_address;
    }

    uint64_t VulkanGPUBuffer::GetSize() const
    {
        return size;
    }

    void* VulkanGPUBuffer::Lock()
    {
        void* pointer = nullptr;
        VkResult result = vmaMapMemory(g_memory_allocator, allocation, &pointer);
        ensure(result == VK_SUCCESS);
        return pointer;
    }

    void VulkanGPUBuffer::Unlock()
    {
        vmaUnmapMemory(g_memory_allocator, allocation);
    }

    VulkanGPUAccelerationStructure::~VulkanGPUAccelerationStructure()
    {
        if (acceleration_structure != VK_NULL_HANDLE)
        {
            RHI::vkDestroyAccelerationStructureKHR(g_logical_device, acceleration_structure, nullptr);
        }
    }

    void VulkanGPUAccelerationStructure::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, reinterpret_cast<uint64_t>(acceleration_structure), debug_name);
    }

    VulkanGPUAccelerationStructureBuilder::VulkanGPUAccelerationStructureBuilder(GPUAccelerationStructureType type)
    {
        build_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
        build_info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;

        if (type == GPUAccelerationStructureType::TopLevel)
        {
            build_info.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
            build_info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;

            VkAccelerationStructureGeometryKHR geometry = {};
            geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
            geometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
            geometry.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;

            geometries.push_back(geometry);
            primitive_counts.push_back(0);
            ranges.push_back({});
        }
        else
        {
            build_info.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
            build_info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        }
    }

    void VulkanGPUAccelerationStructureBuilder::AddTriangles(const GPUAccelerationStructureTriangles& triangles)
    {
        VkAccelerationStructureGeometryKHR geometry = {};
        geometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
        geometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
        geometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
        geometry.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        geometry.geometry.triangles.vertexFormat = GetVkFormat(triangles.vertex_format);
        geometry.geometry.triangles.vertexData.deviceAddress = triangles.vertex_buffer->GetVirtualAddress() + triangles.vertex_offset;
        geometry.geometry.triangles.vertexStride = triangles.vertex_stride;
        geometry.geometry.triangles.maxVertex = triangles.vertex_count - 1;
        geometry.geometry.triangles.indexType = VK_INDEX_TYPE_UINT32;
        geometry.geometry.triangles.indexData.deviceAddress = triangles.index_buffer->GetVirtualAddress() + triangles.index_offset;

        VkAccelerationStructureBuildRangeInfoKHR range = {};
        range.primitiveCount = triangles.index_count / 3;

        geometries.push_back(geometry);
        primitive_counts.push_back(range.primitiveCount);
        ranges.push_back(range);
    }

    void VulkanGPUAccelerationStructureBuilder::SetInstances(const GPUBuffer* instance_buffer, uint64_t offset, uint32_t count)
    {
        geometries[0].geometry.instances.data.deviceAddress = instance_buffer->GetVirtualAddress() + offset;
        primitive_counts[0] = count;
        ranges[0].primitiveCount = count;
    }

    GPUAccelerationStructureSizes VulkanGPUAccelerationStructureBuilder::GetSizes() const
    {
        const VkAccelerationStructureBuildGeometryInfoKHR info = GetBuildInfo();

        VkAccelerationStructureBuildSizesInfoKHR build_sizes_info = {};
        build_sizes_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;

        RHI::vkGetAccelerationStructureBuildSizesKHR(g_logical_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, primitive_counts.data(), &build_sizes_info);

        GPUAccelerationStructureSizes sizes = {};
        sizes.structure_size = build_sizes_info.accelerationStructureSize;
        sizes.scratch_size = build_sizes_info.buildScratchSize;
        return sizes;
    }

    VkAccelerationStructureBuildGeometryInfoKHR VulkanGPUAccelerationStructureBuilder::GetBuildInfo() const
    {
        VkAccelerationStructureBuildGeometryInfoKHR info = build_info;
        info.geometryCount = static_cast<uint32_t>(geometries.size());
        info.pGeometries = geometries.data();
        return info;
    }

    VulkanGPUTexture::~VulkanGPUTexture()
    {
        for (VkImageView view : srvs)
        {
            if (view != VK_NULL_HANDLE)
            {
                RHI::vkDestroyImageView(g_logical_device, view, nullptr);
            }
        }

        for (VkImageView view : rtvs)
        {
            if (view != VK_NULL_HANDLE)
            {
                RHI::vkDestroyImageView(g_logical_device, view, nullptr);
            }
        }

        for (VkImageView view : dsvs)
        {
            if (view != VK_NULL_HANDLE)
            {
                RHI::vkDestroyImageView(g_logical_device, view, nullptr);
            }
        }

        for (VkImageView view : uavs)
        {
            if (view != VK_NULL_HANDLE)
            {
                RHI::vkDestroyImageView(g_logical_device, view, nullptr);
            }
        }

        if (texture != VK_NULL_HANDLE && allocation != nullptr)
        {
            vmaDestroyImage(g_memory_allocator, texture, allocation);
        }
    }

    void VulkanGPUTexture::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_IMAGE, reinterpret_cast<uint64_t>(texture), debug_name);
    }

    uint64_t VulkanGPUTexture::GetSize() const
    {
        return size;
    }

    VkImageView VulkanGPUTexture::GetSRV(uint32_t mip) const
    {
        const size_t index = (mip == ALL_MIPS) ? 0 : static_cast<size_t>(mip) + 1;
        ensure(index < srvs.size());
        return srvs[index];
    }

    VkImageView VulkanGPUTexture::GetRTV(uint32_t mip, uint32_t layer) const
    {
        const size_t index = static_cast<size_t>(layer) * mip_level_count + mip;
        ensure(index < rtvs.size());
        return rtvs[index];
    }

    VkImageView VulkanGPUTexture::GetDSV(uint32_t mip, uint32_t layer) const
    {
        const size_t index = static_cast<size_t>(layer) * mip_level_count + mip;
        ensure(index < dsvs.size());
        return dsvs[index];
    }

    VulkanGPUSampler::~VulkanGPUSampler()
    {
        if (sampler != VK_NULL_HANDLE)
        {
            RHI::vkDestroySampler(g_logical_device, sampler, nullptr);
        }
    }

    void VulkanGPUSampler::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_SAMPLER, reinterpret_cast<uint64_t>(sampler), debug_name);
    }

    VulkanGPUShader::~VulkanGPUShader()
    {
        if (module != VK_NULL_HANDLE)
        {
            RHI::vkDestroyShaderModule(g_logical_device, module, nullptr);
        }
    }

    VulkanGPUGraphicsPipeline::~VulkanGPUGraphicsPipeline()
    {
        if (pipeline != VK_NULL_HANDLE)
        {
            RHI::vkDestroyPipeline(g_logical_device, pipeline, nullptr);
        }
    }

    void VulkanGPUGraphicsPipeline::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(pipeline), debug_name);
    }

    VulkanGPUComputePipeline::~VulkanGPUComputePipeline()
    {
        if (pipeline != VK_NULL_HANDLE)
        {
            RHI::vkDestroyPipeline(g_logical_device, pipeline, nullptr);
        }
    }

    void VulkanGPUComputePipeline::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_PIPELINE, reinterpret_cast<uint64_t>(pipeline), debug_name);
    }

    VulkanGPUSemaphore::~VulkanGPUSemaphore()
    {
        if (semaphore != VK_NULL_HANDLE)
        {
            RHI::vkDestroySemaphore(g_logical_device, semaphore, nullptr);
        }
    }

    void VulkanGPUSemaphore::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_SEMAPHORE, reinterpret_cast<uint64_t>(semaphore), debug_name);
    }

    uint64_t VulkanGPUSemaphore::GetValue() const
    {
        uint64_t value = 0;
        VkResult result = RHI::vkGetSemaphoreCounterValue(g_logical_device, semaphore, &value);
        ensure(result == VK_SUCCESS);
        return value;
    }

    void VulkanGPUSemaphore::Signal(uint64_t value)
    {
        VkSemaphoreSignalInfo signal_info = {};
        signal_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
        signal_info.semaphore = semaphore;
        signal_info.value = value;
        VkResult result = RHI::vkSignalSemaphore(g_logical_device, &signal_info);
        ensure(result == VK_SUCCESS);
    }

    bool VulkanGPUSemaphore::Wait(uint64_t value, uint64_t timeout_ns) const
    {
        VkSemaphoreWaitInfo wait_info = {};
        wait_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        wait_info.semaphoreCount = 1;
        wait_info.pSemaphores = &semaphore;
        wait_info.pValues = &value;

        VkResult result = RHI::vkWaitSemaphores(g_logical_device, &wait_info, timeout_ns);
        return result == VK_SUCCESS;
    }

    VulkanGPUQueryPool::~VulkanGPUQueryPool()
    {
        if (pool != VK_NULL_HANDLE)
        {
            RHI::vkDestroyQueryPool(g_logical_device, pool, nullptr);
        }
    }

    void VulkanGPUQueryPool::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_QUERY_POOL, reinterpret_cast<uint64_t>(pool), debug_name);
    }

    void VulkanGPUQueryPool::Reset(uint32_t first, uint32_t count)
    {
        RHI::vkResetQueryPool(g_logical_device, pool, first, count);
    }

    bool VulkanGPUQueryPool::GetTimestamps(uint32_t first, uint32_t count, uint64_t* timestamps) const
    {
        const VkResult result = RHI::vkGetQueryPoolResults(g_logical_device, pool, first, count, sizeof(uint64_t) * count, timestamps, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
        return result == VK_SUCCESS;
    }

    VulkanGPUMemoryPool::~VulkanGPUMemoryPool()
    {
        if (pool != nullptr)
        {
            vmaDestroyPool(g_memory_allocator, pool);
        }
    }

    static void DestroySwapchainResources(VulkanGPUSwapchain& sc)
    {
        for (VulkanGPUTexture* texture : sc.textures)
        {
            if (texture == nullptr)
            {
                continue;
            }
            if (sc.surface != VK_NULL_HANDLE)
            {
                texture->texture = VK_NULL_HANDLE;
                texture->allocation = nullptr;
            }
            delete texture;
        }
        sc.textures.clear();

        for (VkSemaphore semaphore : sc.acquire_semaphores)
        {
            if (semaphore != VK_NULL_HANDLE)
            {
                RHI::vkDestroySemaphore(g_logical_device, semaphore, nullptr);
            }
        }
        sc.acquire_semaphores.clear();

        for (VkSemaphore semaphore : sc.present_semaphores)
        {
            if (semaphore != VK_NULL_HANDLE)
            {
                RHI::vkDestroySemaphore(g_logical_device, semaphore, nullptr);
            }
        }
        sc.present_semaphores.clear();
    }

    VulkanGPUSwapchain::~VulkanGPUSwapchain()
    {
        RHI::vkDeviceWaitIdle(g_logical_device);

        DestroySwapchainResources(*this);

        if (swapchain != VK_NULL_HANDLE)
        {
            RHI::vkDestroySwapchainKHR(g_logical_device, swapchain, nullptr);
        }

        if (surface != VK_NULL_HANDLE)
        {
            RHI::vkDestroySurfaceKHR(g_instance, surface, nullptr);
        }
    }

    void VulkanGPUSwapchain::SetDebugName(const char* debug_name)
    {
        if (swapchain != VK_NULL_HANDLE)
        {
            SetDebugNameInternal(VK_OBJECT_TYPE_SWAPCHAIN_KHR, reinterpret_cast<uint64_t>(swapchain), debug_name);
        }
    }

    GPUTexture* VulkanGPUSwapchain::GetBackBufferTexture() const
    {
        return textures[current_image_index];
    }

    bool VulkanGPUSwapchain::AcquireNextBackBuffer()
    {
        if (surface == VK_NULL_HANDLE)
        {
            const uint32_t image_count = static_cast<uint32_t>(textures.size());
            current_image_index = acquire_slot % image_count;
            acquire_slot = (acquire_slot + 1) % image_count;
            acquired_pending_submit = false;
            return true;
        }

        VkResult result = RHI::vkAcquireNextImageKHR(
            g_logical_device,
            swapchain,
            UINT64_MAX,
            acquire_semaphores[acquire_slot],
            VK_NULL_HANDLE,
            &current_image_index);

        if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
        {
            acquired_pending_submit = false;
            return false;
        }

        acquired_pending_submit = true;
        return true;
    }

    void VulkanGPUSwapchain::SetPresentMode(GPUPresentMode mode)
    {
        if (surface != VK_NULL_HANDLE)
        {
            present_mode = ResolvePresentMode(surface, mode);
        }
    }

    void VulkanGPUSwapchain::ResizeBackBuffers(uint32_t width, uint32_t height)
    {
        RHI::vkDeviceWaitIdle(g_logical_device);

        const uint32_t requested_image_count = static_cast<uint32_t>(textures.size());
        DestroySwapchainResources(*this);

        if (surface == VK_NULL_HANDLE)
        {
            extent = { width, height };
            textures.resize(requested_image_count);

            GPUTextureDesc desc = {};
            desc.format = format;
            desc.flags = GPUTextureFlag::RenderTarget | GPUTextureFlag::TransferSrc | GPUTextureFlag::TransferDst;
            desc.dimension = GPUTextureDimension::Texture2D;
            desc.width = extent.width;
            desc.height = extent.height;

            for (uint32_t index = 0; index < requested_image_count; ++index)
            {
                textures[index] = CreateVulkanTexture(desc);
            }

            current_image_index = 0;
            acquire_slot = 0;
            acquired_pending_submit = false;
            return;
        }

        VkSurfaceCapabilitiesKHR surface_capabilities = {};
        RHI::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_physical_device, surface, &surface_capabilities);

        while (surface_capabilities.currentExtent.width == 0 || surface_capabilities.currentExtent.height == 0)
        {
            Application::Get().WaitForEvents();
            RHI::vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_physical_device, surface, &surface_capabilities);
        }

        extent = surface_capabilities.currentExtent.width != UINT32_MAX ? surface_capabilities.currentExtent : VkExtent2D{ width, height };
        extent.width = std::clamp(extent.width, surface_capabilities.minImageExtent.width, surface_capabilities.maxImageExtent.width);
        extent.height = std::clamp(extent.height, surface_capabilities.minImageExtent.height, surface_capabilities.maxImageExtent.height);

        const VkFormat texture_format = GetVkFormat(format);

        uint32_t new_image_count = std::max(requested_image_count, surface_capabilities.minImageCount);
        if (surface_capabilities.maxImageCount > 0 && new_image_count > surface_capabilities.maxImageCount)
        {
            new_image_count = surface_capabilities.maxImageCount;
        }

        VkSwapchainKHR previous_swapchain = swapchain;

        VkSwapchainCreateInfoKHR swapchain_create_info = {};
        swapchain_create_info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        swapchain_create_info.surface = surface;
        swapchain_create_info.minImageCount = new_image_count;
        swapchain_create_info.imageFormat = texture_format;
        swapchain_create_info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        swapchain_create_info.imageExtent = extent;
        swapchain_create_info.imageArrayLayers = 1;
        swapchain_create_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        swapchain_create_info.imageUsage |= surface_capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        swapchain_create_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        swapchain_create_info.preTransform = surface_capabilities.currentTransform;
        swapchain_create_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        swapchain_create_info.presentMode = present_mode;
        swapchain_create_info.clipped = VK_TRUE;
        swapchain_create_info.oldSwapchain = previous_swapchain;

        VkResult result = RHI::vkCreateSwapchainKHR(g_logical_device, &swapchain_create_info, nullptr, &swapchain);
        ensure(result == VK_SUCCESS);

        if (previous_swapchain != VK_NULL_HANDLE)
        {
            RHI::vkDestroySwapchainKHR(g_logical_device, previous_swapchain, nullptr);
        }

        uint32_t actual_image_count = 0;
        RHI::vkGetSwapchainImagesKHR(g_logical_device, swapchain, &actual_image_count, nullptr);
        std::vector<VkImage> images(actual_image_count);
        RHI::vkGetSwapchainImagesKHR(g_logical_device, swapchain, &actual_image_count, images.data());

        textures.resize(actual_image_count);
        present_semaphores.resize(actual_image_count, VK_NULL_HANDLE);
        acquire_semaphores.resize(std::max(actual_image_count, max_frames_in_flight) + 1u, VK_NULL_HANDLE);

        VkSemaphoreCreateInfo semaphore_create_info = {};
        semaphore_create_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

        for (uint32_t index = 0; index < actual_image_count; ++index)
        {
            VulkanGPUTexture* texture = new VulkanGPUTexture();
            texture->texture = images[index];
            texture->allocation = nullptr;
            texture->mip_level_count = 1;
            texture->layer_count = 1;
            texture->aspect_mask = VK_IMAGE_ASPECT_COLOR_BIT;

            VkImageViewCreateInfo view_info = {};
            view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            view_info.image = images[index];
            view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view_info.format = texture_format;
            view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            view_info.subresourceRange.baseMipLevel = 0;
            view_info.subresourceRange.levelCount = 1;
            view_info.subresourceRange.baseArrayLayer = 0;
            view_info.subresourceRange.layerCount = 1;

            VkImageView rtv = VK_NULL_HANDLE;
            result = RHI::vkCreateImageView(g_logical_device, &view_info, nullptr, &rtv);
            ensure(result == VK_SUCCESS);
            texture->rtvs.push_back(rtv);

            textures[index] = texture;

            result = RHI::vkCreateSemaphore(g_logical_device, &semaphore_create_info, nullptr, &present_semaphores[index]);
            ensure(result == VK_SUCCESS);
        }

        for (VkSemaphore& semaphore : acquire_semaphores)
        {
            result = RHI::vkCreateSemaphore(g_logical_device, &semaphore_create_info, nullptr, &semaphore);
            ensure(result == VK_SUCCESS);
        }

        current_image_index = 0;
        acquire_slot = 0;
        acquired_pending_submit = false;
    }

    Vector2i VulkanGPUSwapchain::GetBackBufferSize() const
    {
        return Vector2i(static_cast<int32_t>(extent.width), static_cast<int32_t>(extent.height));
    }

    GPUFormat VulkanGPUSwapchain::GetFormat() const
    {
        return format;
    }

    uint32_t VulkanGPUSwapchain::GetImageCount() const
    {
        return static_cast<uint32_t>(textures.size());
    }

    uint32_t VulkanGPUSwapchain::GetCurrentImageIndex() const
    {
        return current_image_index;
    }

    VulkanGPUCommandAllocator::~VulkanGPUCommandAllocator()
    {
        if (pool != VK_NULL_HANDLE)
        {
            RHI::vkDestroyCommandPool(g_logical_device, pool, nullptr);
        }
    }

    void VulkanGPUCommandAllocator::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_COMMAND_POOL, reinterpret_cast<uint64_t>(pool), debug_name);
    }

    GPUQueueType VulkanGPUCommandAllocator::GetQueueType() const
    {
        return queue_type;
    }

    void VulkanGPUCommandAllocator::Reset()
    {
        VkResult result = RHI::vkResetCommandPool(g_logical_device, pool, 0);
        ensure(result == VK_SUCCESS);
    }

    VulkanGPUCommandList::~VulkanGPUCommandList()
    {
        if (command_buffer != VK_NULL_HANDLE && owner_pool != VK_NULL_HANDLE)
        {
            RHI::vkFreeCommandBuffers(g_logical_device, owner_pool, 1, &command_buffer);
        }
    }

    void VulkanGPUCommandList::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_COMMAND_BUFFER, reinterpret_cast<uint64_t>(command_buffer), debug_name);
    }

    void VulkanGPUCommandList::Begin()
    {
        VkCommandBufferBeginInfo begin_info = {};
        begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        VkResult result = RHI::vkBeginCommandBuffer(command_buffer, &begin_info);
        ensure(result == VK_SUCCESS);

        if (queue_type == GPUQueueType::Transfer)
        {
            return;
        }

        if (queue_type == GPUQueueType::Graphics)
        {
            RHI::vkCmdBindDescriptorSets(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipeline_layout, 0, 1, &g_descriptor_set, 0, nullptr);
        }
        RHI::vkCmdBindDescriptorSets(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, g_pipeline_layout, 0, 1, &g_descriptor_set, 0, nullptr);
    }

    void VulkanGPUCommandList::End()
    {
        VkResult result = RHI::vkEndCommandBuffer(command_buffer);
        ensure(result == VK_SUCCESS);
    }

    void VulkanGPUCommandList::BeginRenderPass(const GPURenderPass* render_pass)
    {
        VkRenderingAttachmentInfo color_attachments[MAX_COLOR_ATTACHMENT_COUNT] = {};
        for (uint32_t index = 0; index < render_pass->color_attachment_count; ++index)
        {
            const GPUColorAttachment* attachment = render_pass->color_attachments[index];
            const VulkanGPUTexture* texture = static_cast<const VulkanGPUTexture*>(attachment->texture);

            color_attachments[index].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            color_attachments[index].imageView = texture->GetRTV(attachment->mip, attachment->layer);
            color_attachments[index].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color_attachments[index].loadOp = attachment->load_op == GPULoadOp::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                : attachment->load_op == GPULoadOp::Load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            color_attachments[index].storeOp = attachment->store_op == GPUStoreOp::Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            std::memcpy(&color_attachments[index].clearValue.color.float32, &attachment->clear_value.color, sizeof(float) * 4);
        }

        VkRenderingAttachmentInfo depth_attachment = {};
        if (render_pass->depth_attachment != nullptr)
        {
            const GPUDepthAttachment* attachment = render_pass->depth_attachment;
            const VulkanGPUTexture* texture = static_cast<const VulkanGPUTexture*>(attachment->texture);

            depth_attachment.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            depth_attachment.imageView = texture->GetDSV(attachment->mip, attachment->layer);
            depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            depth_attachment.loadOp = attachment->load_op == GPULoadOp::Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
                : attachment->load_op == GPULoadOp::Load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            depth_attachment.storeOp = attachment->store_op == GPUStoreOp::Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
            std::memcpy(&depth_attachment.clearValue.depthStencil, &attachment->clear_value.depth_stencil, sizeof(VkClearDepthStencilValue));
        }

        VkRenderingInfo rendering_info = {};
        rendering_info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
        rendering_info.renderArea = { { 0, 0 }, { render_pass->render_width, render_pass->render_height } };
        rendering_info.layerCount = 1;
        rendering_info.colorAttachmentCount = render_pass->color_attachment_count;
        rendering_info.pColorAttachments = color_attachments;
        rendering_info.pDepthAttachment = render_pass->depth_attachment != nullptr ? &depth_attachment : nullptr;

        RHI::vkCmdBeginRendering(command_buffer, &rendering_info);
    }

    void VulkanGPUCommandList::EndRenderPass()
    {
        RHI::vkCmdEndRendering(command_buffer);
    }

    void VulkanGPUCommandList::SetGraphicsPipeline(const GPUGraphicsPipeline* pipeline)
    {
        RHI::vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, static_cast<const VulkanGPUGraphicsPipeline*>(pipeline)->pipeline);
    }

    void VulkanGPUCommandList::SetComputePipeline(const GPUComputePipeline* compute_pipeline)
    {
        RHI::vkCmdBindPipeline(command_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, static_cast<const VulkanGPUComputePipeline*>(compute_pipeline)->pipeline);
    }

    void VulkanGPUCommandList::SetViewport(float x, float y, float width, float height, float min_depth, float max_depth)
    {
        const VkViewport viewport = { x, y, width, height, min_depth, max_depth };
        RHI::vkCmdSetViewport(command_buffer, 0, 1, &viewport);
    }

    void VulkanGPUCommandList::SetScissor(int32_t x, int32_t y, uint32_t width, uint32_t height)
    {
        const VkRect2D scissor = { { x, y }, { width, height } };
        RHI::vkCmdSetScissor(command_buffer, 0, 1, &scissor);
    }

    void VulkanGPUCommandList::SetPushConstants(const void* data, uint32_t size)
    {
        RHI::vkCmdPushConstants(command_buffer, g_pipeline_layout, VK_SHADER_STAGE_ALL, 0, size, data);
    }

    void VulkanGPUCommandList::SetIndexBuffer(const GPUBuffer* buffer, uint64_t offset)
    {
        RHI::vkCmdBindIndexBuffer(command_buffer, static_cast<const VulkanGPUBuffer*>(buffer)->buffer, offset, VK_INDEX_TYPE_UINT32);
    }

    void VulkanGPUCommandList::Draw(uint32_t vertex_count, uint32_t instance_count, uint32_t first_vertex, uint32_t first_instance)
    {
        RHI::vkCmdDraw(command_buffer, vertex_count, instance_count, first_vertex, first_instance);
    }

    void VulkanGPUCommandList::DrawIndexed(uint32_t index_count, uint32_t instance_count, uint32_t first_index, int32_t vertex_offset, uint32_t first_instance)
    {
        RHI::vkCmdDrawIndexed(command_buffer, index_count, instance_count, first_index, vertex_offset, first_instance);
    }

    void VulkanGPUCommandList::DrawIndirect(const GPUBuffer* buffer, uint64_t offset, uint32_t draw_count)
    {
        RHI::vkCmdDrawIndirect(command_buffer, static_cast<const VulkanGPUBuffer*>(buffer)->buffer, offset, draw_count, sizeof(VkDrawIndirectCommand));
    }

    void VulkanGPUCommandList::DrawIndexedIndirect(const GPUBuffer* buffer, uint64_t offset, uint32_t draw_count)
    {
        RHI::vkCmdDrawIndexedIndirect(command_buffer, static_cast<const VulkanGPUBuffer*>(buffer)->buffer, offset, draw_count, sizeof(VkDrawIndexedIndirectCommand));
    }

    void VulkanGPUCommandList::DrawIndexedIndirectCount(const GPUBuffer* buffer, uint64_t offset, const GPUBuffer* count_buffer, uint64_t count_offset, uint32_t max_draw_count)
    {
        RHI::vkCmdDrawIndexedIndirectCount(
            command_buffer,
            static_cast<const VulkanGPUBuffer*>(buffer)->buffer,
            offset,
            static_cast<const VulkanGPUBuffer*>(count_buffer)->buffer,
            count_offset,
            max_draw_count,
            sizeof(VkDrawIndexedIndirectCommand));
    }

    void VulkanGPUCommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z)
    {
        RHI::vkCmdDispatch(command_buffer, x, y, z);
    }

    void VulkanGPUCommandList::DispatchIndirect(const GPUBuffer* buffer, uint64_t offset)
    {
        RHI::vkCmdDispatchIndirect(command_buffer, static_cast<const VulkanGPUBuffer*>(buffer)->buffer, offset);
    }

    void VulkanGPUCommandList::FillBuffer(GPUBuffer* buffer, uint64_t size, uint64_t offset, uint32_t value)
    {
        RHI::vkCmdFillBuffer(command_buffer, static_cast<const VulkanGPUBuffer*>(buffer)->buffer, offset, size, value);
    }

    void VulkanGPUCommandList::CopyBufferToBuffer(const GPUBuffer* src, GPUBuffer* dst, uint64_t size, uint64_t src_offset, uint64_t dst_offset)
    {
        VkBufferCopy2 region = {};
        region.sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2;
        region.srcOffset = src_offset;
        region.dstOffset = dst_offset;
        region.size = size;

        VkCopyBufferInfo2 copy_info = {};
        copy_info.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2;
        copy_info.srcBuffer = static_cast<const VulkanGPUBuffer*>(src)->buffer;
        copy_info.dstBuffer = static_cast<const VulkanGPUBuffer*>(dst)->buffer;
        copy_info.regionCount = 1;
        copy_info.pRegions = &region;

        RHI::vkCmdCopyBuffer2(command_buffer, &copy_info);
    }

    void VulkanGPUCommandList::CopyBufferToTexture(const GPUBuffer* src, uint64_t src_offset, GPUTexture* dst, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer)
    {
        const VulkanGPUTexture* dst_texture = static_cast<const VulkanGPUTexture*>(dst);

        VkBufferImageCopy2 region = {};
        region.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2;
        region.bufferOffset = src_offset;
        region.imageSubresource.aspectMask = dst_texture->aspect_mask;
        region.imageSubresource.mipLevel = mip;
        region.imageSubresource.baseArrayLayer = layer;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = { 0, 0, 0 };
        region.imageExtent = { width, height, 1 };

        VkCopyBufferToImageInfo2 copy_info = {};
        copy_info.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2;
        copy_info.srcBuffer = static_cast<const VulkanGPUBuffer*>(src)->buffer;
        copy_info.dstImage = dst_texture->texture;
        copy_info.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        copy_info.regionCount = 1;
        copy_info.pRegions = &region;

        RHI::vkCmdCopyBufferToImage2(command_buffer, &copy_info);
    }

    void VulkanGPUCommandList::CopyTextureToBuffer(const GPUTexture* src, uint32_t width, uint32_t height, uint32_t mip, uint32_t layer, GPUBuffer* dst, uint64_t dst_offset)
    {
        const VulkanGPUTexture* src_texture = static_cast<const VulkanGPUTexture*>(src);

        VkBufferImageCopy2 region = {};
        region.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2;
        region.bufferOffset = dst_offset;
        region.imageSubresource.aspectMask = src_texture->aspect_mask;
        region.imageSubresource.mipLevel = mip;
        region.imageSubresource.baseArrayLayer = layer;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = { 0, 0, 0 };
        region.imageExtent = { width, height, 1 };

        VkCopyImageToBufferInfo2 copy_info = {};
        copy_info.sType = VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2;
        copy_info.srcImage = src_texture->texture;
        copy_info.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        copy_info.dstBuffer = static_cast<const VulkanGPUBuffer*>(dst)->buffer;
        copy_info.regionCount = 1;
        copy_info.pRegions = &region;

        RHI::vkCmdCopyImageToBuffer2(command_buffer, &copy_info);
    }

    void VulkanGPUCommandList::CopyTextureToTexture(const GPUTexture* src, GPUTexture* dst, uint32_t width, uint32_t height)
    {
        const VulkanGPUTexture* src_texture = static_cast<const VulkanGPUTexture*>(src);
        const VulkanGPUTexture* dst_texture = static_cast<const VulkanGPUTexture*>(dst);

        VkImageBlit2 region = {};
        region.sType = VK_STRUCTURE_TYPE_IMAGE_BLIT_2;
        region.srcSubresource.aspectMask = src_texture->aspect_mask;
        region.srcSubresource.layerCount = 1;
        region.srcOffsets[1] = { static_cast<int32_t>(width), static_cast<int32_t>(height), 1 };
        region.dstSubresource.aspectMask = dst_texture->aspect_mask;
        region.dstSubresource.layerCount = 1;
        region.dstOffsets[1] = { static_cast<int32_t>(width), static_cast<int32_t>(height), 1 };

        VkBlitImageInfo2 blit_info = {};
        blit_info.sType = VK_STRUCTURE_TYPE_BLIT_IMAGE_INFO_2;
        blit_info.srcImage = src_texture->texture;
        blit_info.srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        blit_info.dstImage = dst_texture->texture;
        blit_info.dstImageLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        blit_info.regionCount = 1;
        blit_info.pRegions = &region;
        blit_info.filter = VK_FILTER_LINEAR;

        RHI::vkCmdBlitImage2(command_buffer, &blit_info);
    }

    void VulkanGPUCommandList::Barrier(const GPUBufferBarrier* buffer_barriers, uint32_t buffer_barrier_count, const GPUTextureBarrier* texture_barriers, uint32_t texture_barrier_count)
    {
        constexpr uint32_t StackCapacity = 16;

        VkBufferMemoryBarrier2 stack_buffer_barriers[StackCapacity];
        std::vector<VkBufferMemoryBarrier2> heap_buffer_barriers;
        VkBufferMemoryBarrier2* dst_buffer_barriers = stack_buffer_barriers;
        if (buffer_barrier_count > StackCapacity)
        {
            heap_buffer_barriers.resize(buffer_barrier_count);
            dst_buffer_barriers = heap_buffer_barriers.data();
        }

        uint32_t out_buffer_count = 0;
        for (uint32_t index = 0; index < buffer_barrier_count; ++index)
        {
            const VulkanGPUBuffer* native_buffer = static_cast<const VulkanGPUBuffer*>(buffer_barriers[index].buffer);

            VkPipelineStageFlags2 src_stage = VK_PIPELINE_STAGE_2_NONE;
            VkPipelineStageFlags2 dst_stage = VK_PIPELINE_STAGE_2_NONE;
            VkAccessFlags2 src_access = VK_ACCESS_2_NONE;
            VkAccessFlags2 dst_access = VK_ACCESS_2_NONE;

            GetBarrierInfo(buffer_barriers[index].src_access, src_stage, src_access);
            GetBarrierInfo(buffer_barriers[index].dst_access, dst_stage, dst_access);

            if (!GetQueueTransferInfo(queue_type, buffer_barriers[index].src_queue, buffer_barriers[index].dst_queue, src_access, dst_stage, dst_access))
            {
                continue;
            }

            VkBufferMemoryBarrier2& barrier = dst_buffer_barriers[out_buffer_count++];
            barrier = {};
            barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
            barrier.srcStageMask = src_stage;
            barrier.srcAccessMask = src_access;
            barrier.dstStageMask = dst_stage;
            barrier.dstAccessMask = dst_access;
            barrier.srcQueueFamilyIndex = GetQueueFamily(buffer_barriers[index].src_queue);
            barrier.dstQueueFamilyIndex = GetQueueFamily(buffer_barriers[index].dst_queue);
            barrier.buffer = native_buffer->buffer;
            barrier.offset = 0;
            barrier.size = VK_WHOLE_SIZE;
        }

        VkImageMemoryBarrier2 stack_image_barriers[StackCapacity];
        std::vector<VkImageMemoryBarrier2> heap_image_barriers;
        VkImageMemoryBarrier2* dst_image_barriers = stack_image_barriers;
        if (texture_barrier_count > StackCapacity)
        {
            heap_image_barriers.resize(texture_barrier_count);
            dst_image_barriers = heap_image_barriers.data();
        }

        uint32_t out_image_count = 0;
        for (uint32_t index = 0; index < texture_barrier_count; ++index)
        {
            const VulkanGPUTexture* native = static_cast<const VulkanGPUTexture*>(texture_barriers[index].texture);

            VkImageLayout old_layout = VK_IMAGE_LAYOUT_UNDEFINED;
            VkImageLayout new_layout = VK_IMAGE_LAYOUT_UNDEFINED;
            VkPipelineStageFlags2 src_stage = VK_PIPELINE_STAGE_2_NONE;
            VkPipelineStageFlags2 dst_stage = VK_PIPELINE_STAGE_2_NONE;
            VkAccessFlags2 src_access = VK_ACCESS_2_NONE;
            VkAccessFlags2 dst_access = VK_ACCESS_2_NONE;

            GetBarrierInfo(texture_barriers[index].old_layout, old_layout, src_stage, src_access);
            GetBarrierInfo(texture_barriers[index].new_layout, new_layout, dst_stage, dst_access);

            if (!GetQueueTransferInfo(queue_type, texture_barriers[index].src_queue, texture_barriers[index].dst_queue, src_access, dst_stage, dst_access))
            {
                continue;
            }

            VkImageMemoryBarrier2& barrier = dst_image_barriers[out_image_count++];
            barrier = {};
            barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            barrier.oldLayout = old_layout;
            barrier.newLayout = new_layout;
            barrier.srcStageMask = src_stage;
            barrier.srcAccessMask = src_access;
            barrier.dstStageMask = dst_stage;
            barrier.dstAccessMask = dst_access;
            barrier.srcQueueFamilyIndex = GetQueueFamily(texture_barriers[index].src_queue);
            barrier.dstQueueFamilyIndex = GetQueueFamily(texture_barriers[index].dst_queue);
            barrier.image = native->texture;
            barrier.subresourceRange.aspectMask = native->aspect_mask;
            barrier.subresourceRange.baseMipLevel = texture_barriers[index].base_mip;
            barrier.subresourceRange.levelCount = texture_barriers[index].mip_count != 0 ? texture_barriers[index].mip_count : VK_REMAINING_MIP_LEVELS;
            barrier.subresourceRange.baseArrayLayer = texture_barriers[index].base_layer;
            barrier.subresourceRange.layerCount = texture_barriers[index].layer_count != 0 ? texture_barriers[index].layer_count : VK_REMAINING_ARRAY_LAYERS;
        }

        if (out_buffer_count == 0 && out_image_count == 0)
        {
            return;
        }

        VkDependencyInfo dependency_info = {};
        dependency_info.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        dependency_info.imageMemoryBarrierCount = out_image_count;
        dependency_info.pImageMemoryBarriers = out_image_count > 0 ? dst_image_barriers : nullptr;
        dependency_info.bufferMemoryBarrierCount = out_buffer_count;
        dependency_info.pBufferMemoryBarriers = out_buffer_count > 0 ? dst_buffer_barriers : nullptr;

        RHI::vkCmdPipelineBarrier2(command_buffer, &dependency_info);
    }

    void VulkanGPUCommandList::BuildAccelerationStructure(const GPUAccelerationStructureBuilder* builder, GPUAccelerationStructure* destination, GPUBuffer* scratch)
    {
        const VulkanGPUAccelerationStructureBuilder* vulkan_builder = static_cast<const VulkanGPUAccelerationStructureBuilder*>(builder);

        VkAccelerationStructureBuildGeometryInfoKHR build_info = vulkan_builder->GetBuildInfo();
        build_info.dstAccelerationStructure = static_cast<VulkanGPUAccelerationStructure*>(destination)->acceleration_structure;
        build_info.scratchData.deviceAddress = scratch->GetVirtualAddress();

        const VkAccelerationStructureBuildRangeInfoKHR* ranges = vulkan_builder->ranges.data();
        RHI::vkCmdBuildAccelerationStructuresKHR(command_buffer, 1, &build_info, &ranges);
    }

    void VulkanGPUCommandList::BeginLabel(const char* name)
    {
        if (name == nullptr || RHI::vkCmdBeginDebugUtilsLabelEXT == nullptr)
        {
            return;
        }

        VkDebugUtilsLabelEXT label = {};
        label.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
        label.pLabelName = name;
        RHI::vkCmdBeginDebugUtilsLabelEXT(command_buffer, &label);
    }

    void VulkanGPUCommandList::EndLabel()
    {
        if (RHI::vkCmdEndDebugUtilsLabelEXT == nullptr)
        {
            return;
        }

        RHI::vkCmdEndDebugUtilsLabelEXT(command_buffer);
    }

    void VulkanGPUCommandList::WriteTimestamp(GPUQueryPool* pool, uint32_t index)
    {
        RHI::vkCmdWriteTimestamp2(command_buffer, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, static_cast<VulkanGPUQueryPool*>(pool)->pool, index);
    }

    void VulkanGPUQueue::SetDebugName(const char* debug_name)
    {
        SetDebugNameInternal(VK_OBJECT_TYPE_QUEUE, reinterpret_cast<uint64_t>(queue), debug_name);
    }

    GPUQueueType VulkanGPUQueue::GetType() const
    {
        return type;
    }

    void VulkanGPUQueue::Submit(const GPUSubmitInfo& info)
    {
        constexpr uint32_t StackCapacity = 16;

        VkCommandBufferSubmitInfo stack_cmds[StackCapacity];
        std::vector<VkCommandBufferSubmitInfo> heap_cmds;
        VkCommandBufferSubmitInfo* cmd_infos = stack_cmds;
        if (info.command_list_count > StackCapacity)
        {
            heap_cmds.resize(info.command_list_count);
            cmd_infos = heap_cmds.data();
        }

        for (uint32_t index = 0; index < info.command_list_count; ++index)
        {
            cmd_infos[index] = {};
            cmd_infos[index].sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO;
            cmd_infos[index].commandBuffer = static_cast<VulkanGPUCommandList*>(info.command_lists[index])->command_buffer;
        }

        VulkanGPUSwapchain* vulkan_swapchain = static_cast<VulkanGPUSwapchain*>(info.swapchain);
        const bool sync_wsi = vulkan_swapchain != nullptr && vulkan_swapchain->surface != VK_NULL_HANDLE && vulkan_swapchain->acquired_pending_submit;

        const uint32_t total_wait_count = info.wait_count + (sync_wsi ? 1u : 0u);
        VkSemaphoreSubmitInfo stack_waits[StackCapacity];
        std::vector<VkSemaphoreSubmitInfo> heap_waits;
        VkSemaphoreSubmitInfo* wait_infos = stack_waits;
        if (total_wait_count > StackCapacity)
        {
            heap_waits.resize(total_wait_count);
            wait_infos = heap_waits.data();
        }

        for (uint32_t index = 0; index < info.wait_count; ++index)
        {
            wait_infos[index] = {};
            wait_infos[index].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            wait_infos[index].semaphore = static_cast<const VulkanGPUSemaphore*>(info.waits[index].semaphore)->semaphore;
            wait_infos[index].value = info.waits[index].value;
            wait_infos[index].stageMask = GetVkPipelineStageFlags2(info.waits[index].stage);
        }

        const uint32_t total_signal_count = info.signal_count + (sync_wsi ? 1u : 0u);
        VkSemaphoreSubmitInfo stack_signals[StackCapacity];
        std::vector<VkSemaphoreSubmitInfo> heap_signals;
        VkSemaphoreSubmitInfo* signal_infos = stack_signals;
        if (total_signal_count > StackCapacity)
        {
            heap_signals.resize(total_signal_count);
            signal_infos = heap_signals.data();
        }

        for (uint32_t index = 0; index < info.signal_count; ++index)
        {
            signal_infos[index] = {};
            signal_infos[index].sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            signal_infos[index].semaphore = static_cast<const VulkanGPUSemaphore*>(info.signals[index].semaphore)->semaphore;
            signal_infos[index].value = info.signals[index].value;
            signal_infos[index].stageMask = GetVkPipelineStageFlags2(info.signals[index].stage);
        }

        if (sync_wsi)
        {
            VkSemaphoreSubmitInfo& wait_wsi = wait_infos[info.wait_count];
            wait_wsi = {};
            wait_wsi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            wait_wsi.semaphore = vulkan_swapchain->acquire_semaphores[vulkan_swapchain->acquire_slot];
            wait_wsi.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

            VkSemaphoreSubmitInfo& signal_wsi = signal_infos[info.signal_count];
            signal_wsi = {};
            signal_wsi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
            signal_wsi.semaphore = vulkan_swapchain->present_semaphores[vulkan_swapchain->current_image_index];
            signal_wsi.stageMask = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;

            vulkan_swapchain->acquire_slot = (vulkan_swapchain->acquire_slot + 1u) % static_cast<uint32_t>(vulkan_swapchain->acquire_semaphores.size());
            vulkan_swapchain->acquired_pending_submit = false;
        }

        VkSubmitInfo2 submit_info = {};
        submit_info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2;
        submit_info.commandBufferInfoCount = info.command_list_count;
        submit_info.pCommandBufferInfos = info.command_list_count > 0 ? cmd_infos : nullptr;
        submit_info.waitSemaphoreInfoCount = total_wait_count;
        submit_info.pWaitSemaphoreInfos = total_wait_count > 0 ? wait_infos : nullptr;
        submit_info.signalSemaphoreInfoCount = total_signal_count;
        submit_info.pSignalSemaphoreInfos = total_signal_count > 0 ? signal_infos : nullptr;

        VkResult result = RHI::vkQueueSubmit2(queue, 1, &submit_info, VK_NULL_HANDLE);
        ensure(result == VK_SUCCESS, "vkQueueSubmit2 returned VkResult %d", static_cast<int>(result));
    }

    bool VulkanGPUQueue::Present(GPUSwapchain* swapchain)
    {
        VulkanGPUSwapchain* vulkan_swapchain = static_cast<VulkanGPUSwapchain*>(swapchain);
        if (vulkan_swapchain == nullptr || vulkan_swapchain->surface == VK_NULL_HANDLE)
        {
            return true;
        }

        VkPresentInfoKHR present_info = {};
        present_info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        present_info.waitSemaphoreCount = 1;
        present_info.pWaitSemaphores = &vulkan_swapchain->present_semaphores[vulkan_swapchain->current_image_index];
        present_info.swapchainCount = 1;
        present_info.pSwapchains = &vulkan_swapchain->swapchain;
        present_info.pImageIndices = &vulkan_swapchain->current_image_index;

        VkResult result = RHI::vkQueuePresentKHR(queue, &present_info);
        return result == VK_SUCCESS;
    }

    void VulkanGPUQueue::WaitIdle()
    {
        VkResult result = RHI::vkQueueWaitIdle(queue);
        ensure(result == VK_SUCCESS);
    }

    VulkanRHI::VulkanRHI()
    {
        g_physical_device = VK_NULL_HANDLE;
        g_graphics_family = UINT32_MAX;
        g_compute_family = UINT32_MAX;
        g_transfer_family = UINT32_MAX;
        g_adapter = {};

        RHI::LoadVulkanLibrary();

        VkApplicationInfo application_info = {};
        application_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        application_info.pApplicationName = "Rocket";
        application_info.applicationVersion = VK_MAKE_API_VERSION(1, 0, 0, 0);
        application_info.pEngineName = "Rocket";
        application_info.engineVersion = VK_MAKE_API_VERSION(1, 0, 0, 0);
        application_info.apiVersion = VK_API_VERSION_1_3;

#if VULKAN_VALIDATION_LAYER
        VkDebugUtilsMessengerCreateInfoEXT debug_utils_messenger_create_info = {};
        debug_utils_messenger_create_info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        debug_utils_messenger_create_info.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        debug_utils_messenger_create_info.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        debug_utils_messenger_create_info.pfnUserCallback = &ExecDebugCallback;
#endif

        std::vector<const char*> instance_extensions =
        {
            VK_KHR_SURFACE_EXTENSION_NAME,
            VK_EXT_DEBUG_UTILS_EXTENSION_NAME,
#if defined(_WIN32)
            VK_KHR_WIN32_SURFACE_EXTENSION_NAME
#elif defined(__linux__)
            VK_KHR_XLIB_SURFACE_EXTENSION_NAME
#endif
        };

#if VULKAN_VALIDATION_LAYER
        std::vector<const char*> validation_extensions =
        {
            "VK_LAYER_KHRONOS_validation",
        };

        std::vector<VkValidationFeatureEnableEXT> validation_feature_extensions =
        {
            VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
        };

        VkValidationFeaturesEXT validation_feature_data = {};
        validation_feature_data.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
        validation_feature_data.enabledValidationFeatureCount = static_cast<uint32_t>(validation_feature_extensions.size());
        validation_feature_data.pEnabledValidationFeatures = validation_feature_extensions.data();
        validation_feature_data.pNext = &debug_utils_messenger_create_info;
#endif

        std::vector<const char*> physical_device_extensions =
        {
            "VK_KHR_swapchain"
        };

        const std::vector<const char*> raytracing_extensions =
        {
            "VK_KHR_acceleration_structure",
            "VK_KHR_ray_query",
            "VK_KHR_deferred_host_operations"
        };

        VkInstanceCreateInfo instance_create_info = {};
        instance_create_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        instance_create_info.pApplicationInfo = &application_info;
        instance_create_info.ppEnabledExtensionNames = instance_extensions.data();
        instance_create_info.enabledExtensionCount = static_cast<uint32_t>(instance_extensions.size());
#if VULKAN_VALIDATION_LAYER
        instance_create_info.ppEnabledLayerNames = validation_extensions.data();
        instance_create_info.enabledLayerCount = static_cast<uint32_t>(validation_extensions.size());
        instance_create_info.pNext = &validation_feature_data;
#endif

        RHI::LoadVulkanGlobals();

        VkResult result = RHI::vkCreateInstance(&instance_create_info, nullptr, &g_instance);
        ensure(result == VK_SUCCESS, "Result: %d", result);

        RHI::LoadVulkanInstance(g_instance);
#if VULKAN_VALIDATION_LAYER
        RHI::vkCreateDebugUtilsMessengerEXT(g_instance, &debug_utils_messenger_create_info, nullptr, &g_debug_messenger);
#endif

        uint32_t physical_device_count = 0;
        RHI::vkEnumeratePhysicalDevices(g_instance, &physical_device_count, nullptr);

        std::vector<VkPhysicalDevice> physical_devices(physical_device_count);
        RHI::vkEnumeratePhysicalDevices(g_instance, &physical_device_count, physical_devices.data());

        std::vector<VkPhysicalDevice> discrete_devices;
        std::vector<VkPhysicalDevice> integrated_devices;
        std::vector<VkPhysicalDevice> virtual_devices;

        for (VkPhysicalDevice physical_device : physical_devices)
        {
            VkPhysicalDeviceProperties props = {};
            RHI::vkGetPhysicalDeviceProperties(physical_device, &props);

            if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)        discrete_devices.push_back(physical_device);
            else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) integrated_devices.push_back(physical_device);
            else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU)    virtual_devices.push_back(physical_device);
        }

        std::vector<VkPhysicalDevice> sorted_devices;
        sorted_devices.insert(sorted_devices.end(), discrete_devices.begin(), discrete_devices.end());
        sorted_devices.insert(sorted_devices.end(), integrated_devices.begin(), integrated_devices.end());
        sorted_devices.insert(sorted_devices.end(), virtual_devices.begin(), virtual_devices.end());

        bool has_raytracing_extensions = false;
        for (VkPhysicalDevice physical_device : sorted_devices)
        {
            uint32_t extension_count = 0;
            RHI::vkEnumerateDeviceExtensionProperties(physical_device, nullptr, &extension_count, nullptr);

            std::vector<VkExtensionProperties> extensions(extension_count);
            RHI::vkEnumerateDeviceExtensionProperties(physical_device, nullptr, &extension_count, extensions.data());

            std::unordered_set<std::string_view> required_extensions(physical_device_extensions.begin(), physical_device_extensions.end());
            std::unordered_set<std::string_view> missing_raytracing(raytracing_extensions.begin(), raytracing_extensions.end());

            for (const VkExtensionProperties& extension : extensions)
            {
                required_extensions.erase(extension.extensionName);
                missing_raytracing.erase(extension.extensionName);
            }

            if (required_extensions.empty())
            {
                g_physical_device = physical_device;
                has_raytracing_extensions = missing_raytracing.empty();
                break;
            }
        }
        ensure(g_physical_device != VK_NULL_HANDLE);

        VkPhysicalDeviceProperties physical_device_properties = {};
        RHI::vkGetPhysicalDeviceProperties(g_physical_device, &physical_device_properties);

        VkPhysicalDeviceVulkan12Features query_features_1_2 = {};
        query_features_1_2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;

        VkPhysicalDeviceVulkan13Features query_features_1_3 = {};
        query_features_1_3.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        query_features_1_3.pNext = &query_features_1_2;

        VkPhysicalDeviceFeatures2 query_features = {};
        query_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        query_features.pNext = &query_features_1_3;

        RHI::vkGetPhysicalDeviceFeatures2(g_physical_device, &query_features);

        std::memcpy(g_adapter.device_name, physical_device_properties.deviceName, sizeof(g_adapter.device_name));
        g_adapter.device_id = physical_device_properties.deviceID;

        switch (physical_device_properties.vendorID)
        {
            case 0x10DE: g_adapter.vendor = GPUAdapterVendor::NVIDIA; break;
            case 0x1002: g_adapter.vendor = GPUAdapterVendor::AMD;    break;
            case 0x8086: g_adapter.vendor = GPUAdapterVendor::INTEL;  break;
            default:     g_adapter.vendor = GPUAdapterVendor::Unknown; break;
        }

        g_adapter.timestamp_period = physical_device_properties.limits.timestampPeriod;
        g_adapter.max_texture_dimension_2d = physical_device_properties.limits.maxImageDimension2D;
        g_adapter.max_texture_dimension_3d = physical_device_properties.limits.maxImageDimension3D;
        g_adapter.max_texture_array_layers = physical_device_properties.limits.maxImageArrayLayers;
        g_adapter.max_color_attachments = physical_device_properties.limits.maxColorAttachments;
        g_adapter.max_bind_groups = physical_device_properties.limits.maxBoundDescriptorSets;
        g_adapter.max_bind_group_entries = physical_device_properties.limits.maxDescriptorSetSampledImages;
        g_adapter.max_push_constant_size = physical_device_properties.limits.maxPushConstantsSize;
        g_adapter.max_compute_workgroup_size[0] = physical_device_properties.limits.maxComputeWorkGroupSize[0];
        g_adapter.max_compute_workgroup_size[1] = physical_device_properties.limits.maxComputeWorkGroupSize[1];
        g_adapter.max_compute_workgroup_size[2] = physical_device_properties.limits.maxComputeWorkGroupSize[2];
        g_adapter.max_compute_workgroup_count[0] = physical_device_properties.limits.maxComputeWorkGroupCount[0];
        g_adapter.max_compute_workgroup_count[1] = physical_device_properties.limits.maxComputeWorkGroupCount[1];
        g_adapter.max_compute_workgroup_count[2] = physical_device_properties.limits.maxComputeWorkGroupCount[2];
        g_adapter.max_sampled_textures = physical_device_properties.limits.maxDescriptorSetSampledImages;
        g_adapter.max_storage_textures = physical_device_properties.limits.maxDescriptorSetStorageImages;
        g_adapter.max_uniform_buffers = physical_device_properties.limits.maxDescriptorSetUniformBuffers;
        g_adapter.max_samplers = physical_device_properties.limits.maxDescriptorSetSamplers;
        g_adapter.bindless_support = query_features_1_2.descriptorIndexing && query_features_1_2.runtimeDescriptorArray;
        g_adapter.indirect_draw_support = query_features.features.multiDrawIndirect;
        g_adapter.timestamp_query_support = physical_device_properties.limits.timestampComputeAndGraphics;

        VkPhysicalDeviceAccelerationStructureFeaturesKHR query_as_features = {};
        query_as_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;

        VkPhysicalDeviceRayQueryFeaturesKHR query_rq_features = {};
        query_rq_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        query_rq_features.pNext = &query_as_features;

        if (has_raytracing_extensions)
        {
            VkPhysicalDeviceFeatures2 query_rt_features = {};
            query_rt_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
            query_rt_features.pNext = &query_rq_features;
            RHI::vkGetPhysicalDeviceFeatures2(g_physical_device, &query_rt_features);
        }

        g_adapter.raytracing_support = VULKAN_RAYTRACING && query_as_features.accelerationStructure && query_rq_features.rayQuery && g_adapter.bindless_support && query_as_features.descriptorBindingAccelerationStructureUpdateAfterBind;

        VkPhysicalDeviceVulkan12Features request_features_1_2 = {};
        request_features_1_2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        request_features_1_2.bufferDeviceAddress = VK_TRUE;
        request_features_1_2.bufferDeviceAddressCaptureReplay = query_features_1_2.bufferDeviceAddressCaptureReplay;
        request_features_1_2.descriptorIndexing = VK_TRUE;
        request_features_1_2.runtimeDescriptorArray = VK_TRUE;
        request_features_1_2.descriptorBindingPartiallyBound = VK_TRUE;
        request_features_1_2.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        request_features_1_2.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
        request_features_1_2.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        request_features_1_2.shaderStorageImageArrayNonUniformIndexing = query_features_1_2.shaderStorageImageArrayNonUniformIndexing;
        request_features_1_2.timelineSemaphore = VK_TRUE;
        request_features_1_2.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
        request_features_1_2.hostQueryReset = VK_TRUE;
        request_features_1_2.drawIndirectCount = VK_TRUE;
        request_features_1_2.samplerFilterMinmax = VK_TRUE;

        VkPhysicalDeviceVulkan11Features request_features_1_1 = {};
        request_features_1_1.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        request_features_1_1.pNext = &request_features_1_2;
        request_features_1_1.shaderDrawParameters = VK_TRUE;

        VkPhysicalDeviceVulkan13Features request_features_1_3 = {};
        request_features_1_3.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        request_features_1_3.pNext = &request_features_1_1;
        request_features_1_3.dynamicRendering = VK_TRUE;
        request_features_1_3.synchronization2 = VK_TRUE;

        VkPhysicalDeviceAccelerationStructureFeaturesKHR request_as_features = {};
        request_as_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
        request_as_features.accelerationStructure = VK_TRUE;
        request_as_features.descriptorBindingAccelerationStructureUpdateAfterBind = VK_TRUE;

        VkPhysicalDeviceRayQueryFeaturesKHR request_rq_features = {};
        request_rq_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
        request_rq_features.pNext = &request_as_features;
        request_rq_features.rayQuery = VK_TRUE;

        if (g_adapter.raytracing_support)
        {
            request_features_1_2.pNext = &request_rq_features;
            physical_device_extensions.insert(physical_device_extensions.end(), raytracing_extensions.begin(), raytracing_extensions.end());
        }

        VkPhysicalDeviceFeatures request_features = {};
        request_features.shaderInt64 = VK_TRUE;
        request_features.samplerAnisotropy = VK_TRUE;
        request_features.textureCompressionBC = VK_TRUE;
        request_features.multiDrawIndirect = VK_TRUE;
        request_features.drawIndirectFirstInstance = VK_TRUE;
        request_features.shaderStorageImageArrayDynamicIndexing = VK_TRUE;
        request_features.shaderStorageImageReadWithoutFormat = VK_TRUE;
        request_features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
        request_features.fillModeNonSolid = VK_TRUE;

        uint32_t queue_family_count = 0;
        RHI::vkGetPhysicalDeviceQueueFamilyProperties(g_physical_device, &queue_family_count, nullptr);
        std::vector<VkQueueFamilyProperties> queue_family_data(queue_family_count);
        RHI::vkGetPhysicalDeviceQueueFamilyProperties(g_physical_device, &queue_family_count, queue_family_data.data());

        for (uint32_t index = 0; index < queue_family_count; ++index)
        {
            const VkQueueFlags queue_flags = queue_family_data[index].queueFlags;
            if ((queue_flags & VK_QUEUE_GRAPHICS_BIT) && g_graphics_family == UINT32_MAX)
            {
                g_graphics_family = index;
                g_adapter.timestamp_valid_bits = queue_family_data[index].timestampValidBits;
            }
            else if ((queue_flags & VK_QUEUE_COMPUTE_BIT) && !(queue_flags & VK_QUEUE_GRAPHICS_BIT) && g_compute_family == UINT32_MAX)
            {
                g_compute_family = index;
            }
            else if ((queue_flags & VK_QUEUE_TRANSFER_BIT) && !(queue_flags & VK_QUEUE_GRAPHICS_BIT) && !(queue_flags & VK_QUEUE_COMPUTE_BIT) && g_transfer_family == UINT32_MAX)
            {
                g_transfer_family = index;
            }
        }

        g_adapter.graphics_queue = g_graphics_family != UINT32_MAX;
        g_adapter.compute_queue = g_compute_family != UINT32_MAX;
        g_adapter.transfer_queue = g_transfer_family != UINT32_MAX;

        float queue_priority = 1.0f;
        VkDeviceQueueCreateInfo queue_create_infos[3] = {};
        uint32_t queue_create_count = 0;

        std::unordered_set<uint32_t> unique_queue_families;
        if (g_graphics_family != UINT32_MAX) unique_queue_families.insert(g_graphics_family);
        if (g_compute_family != UINT32_MAX)  unique_queue_families.insert(g_compute_family);
        if (g_transfer_family != UINT32_MAX) unique_queue_families.insert(g_transfer_family);

        for (uint32_t queue_family : unique_queue_families)
        {
            queue_create_infos[queue_create_count].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
            queue_create_infos[queue_create_count].queueFamilyIndex = queue_family;
            queue_create_infos[queue_create_count].queueCount = 1;
            queue_create_infos[queue_create_count].pQueuePriorities = &queue_priority;
            ++queue_create_count;
        }

        VkDeviceCreateInfo logical_device_create_info = {};
        logical_device_create_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        logical_device_create_info.pQueueCreateInfos = queue_create_infos;
        logical_device_create_info.queueCreateInfoCount = queue_create_count;
        logical_device_create_info.pEnabledFeatures = &request_features;
        logical_device_create_info.pNext = &request_features_1_3;
        logical_device_create_info.ppEnabledExtensionNames = physical_device_extensions.data();
        logical_device_create_info.enabledExtensionCount = static_cast<uint32_t>(physical_device_extensions.size());

        result = RHI::vkCreateDevice(g_physical_device, &logical_device_create_info, nullptr, &g_logical_device);
        ensure(result == VK_SUCCESS);

        RHI::LoadVulkanDevice(g_logical_device);

        if (g_compute_family == UINT32_MAX)  g_compute_family = g_graphics_family;
        if (g_transfer_family == UINT32_MAX) g_transfer_family = g_graphics_family;

        RHI::vkGetDeviceQueue(g_logical_device, g_graphics_family, 0, &g_graphics_queue);
        RHI::vkGetDeviceQueue(g_logical_device, g_compute_family, 0, &g_compute_queue);
        RHI::vkGetDeviceQueue(g_logical_device, g_transfer_family, 0, &g_transfer_queue);

        graphics_queue.queue = g_graphics_queue;
        graphics_queue.type = GPUQueueType::Graphics;
        compute_queue.queue = g_compute_queue;
        compute_queue.type = GPUQueueType::Compute;
        transfer_queue.queue = g_transfer_queue;
        transfer_queue.type = GPUQueueType::Transfer;

        VmaVulkanFunctions allocator_functions = {};
        allocator_functions.vkGetInstanceProcAddr = RHI::vkGetInstanceProcAddr;
        allocator_functions.vkGetDeviceProcAddr = RHI::vkGetDeviceProcAddr;
        allocator_functions.vkGetPhysicalDeviceProperties = RHI::vkGetPhysicalDeviceProperties;
        allocator_functions.vkGetPhysicalDeviceMemoryProperties = RHI::vkGetPhysicalDeviceMemoryProperties;
        allocator_functions.vkAllocateMemory = RHI::vkAllocateMemory;
        allocator_functions.vkFreeMemory = RHI::vkFreeMemory;
        allocator_functions.vkMapMemory = RHI::vkMapMemory;
        allocator_functions.vkUnmapMemory = RHI::vkUnmapMemory;
        allocator_functions.vkFlushMappedMemoryRanges = RHI::vkFlushMappedMemoryRanges;
        allocator_functions.vkInvalidateMappedMemoryRanges = RHI::vkInvalidateMappedMemoryRanges;
        allocator_functions.vkBindBufferMemory = RHI::vkBindBufferMemory;
        allocator_functions.vkBindImageMemory = RHI::vkBindImageMemory;
        allocator_functions.vkGetBufferMemoryRequirements = RHI::vkGetBufferMemoryRequirements;
        allocator_functions.vkGetImageMemoryRequirements = RHI::vkGetImageMemoryRequirements;
        allocator_functions.vkCreateBuffer = RHI::vkCreateBuffer;
        allocator_functions.vkDestroyBuffer = RHI::vkDestroyBuffer;
        allocator_functions.vkCreateImage = RHI::vkCreateImage;
        allocator_functions.vkDestroyImage = RHI::vkDestroyImage;
        allocator_functions.vkCmdCopyBuffer = RHI::vkCmdCopyBuffer;
        allocator_functions.vkGetBufferMemoryRequirements2KHR = RHI::vkGetBufferMemoryRequirements2;
        allocator_functions.vkGetImageMemoryRequirements2KHR = RHI::vkGetImageMemoryRequirements2;
        allocator_functions.vkBindBufferMemory2KHR = RHI::vkBindBufferMemory2;
        allocator_functions.vkBindImageMemory2KHR = RHI::vkBindImageMemory2;
        allocator_functions.vkGetPhysicalDeviceMemoryProperties2KHR = RHI::vkGetPhysicalDeviceMemoryProperties2;
        allocator_functions.vkGetDeviceBufferMemoryRequirements = RHI::vkGetDeviceBufferMemoryRequirements;
        allocator_functions.vkGetDeviceImageMemoryRequirements = RHI::vkGetDeviceImageMemoryRequirements;

        VmaAllocatorCreateInfo memory_allocator_create_info = {};
        memory_allocator_create_info.physicalDevice = g_physical_device;
        memory_allocator_create_info.device = g_logical_device;
        memory_allocator_create_info.instance = g_instance;
        memory_allocator_create_info.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
        memory_allocator_create_info.pVulkanFunctions = &allocator_functions;
        memory_allocator_create_info.preferredLargeHeapBlockSize = 64ull << 22;

        VmaDeviceMemoryCallbacks device_memory_callbacks = {};
        device_memory_callbacks.pfnAllocate = LogDeviceMemoryAllocation;
        memory_allocator_create_info.pDeviceMemoryCallbacks = &device_memory_callbacks;

        result = vmaCreateAllocator(&memory_allocator_create_info, &g_memory_allocator);
        ensure(result == VK_SUCCESS);

        const uint32_t sampled_texture_count = std::min<uint32_t>(g_adapter.max_sampled_textures, TEXTURE_COUNT);
        const uint32_t storage_texture_count = std::min<uint32_t>(g_adapter.max_storage_textures, RW_TEXTURE_COUNT);
        const uint32_t sampler_count = std::min<uint32_t>(g_adapter.max_samplers, SAMPLER_COUNT);

        const VkDescriptorSetLayoutBinding bindings[MAX_SHADER_BINDINGS] =
        {
            { BINDING_SAMPLED_IMAGES, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sampled_texture_count, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_STORAGE_IMAGES, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, storage_texture_count, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_SAMPLERS, VK_DESCRIPTOR_TYPE_SAMPLER, sampler_count, VK_SHADER_STAGE_ALL, nullptr },
            { BINDING_ACCELERATION_STRUCTURES, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, MAX_SHADER_RESOURCE_ACCELERATION_STRUCTURES, VK_SHADER_STAGE_ALL, nullptr }
        };

        const VkDescriptorPoolSize pool_sizes[MAX_SHADER_BINDINGS] =
        {
            { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, sampled_texture_count },
            { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, storage_texture_count },
            { VK_DESCRIPTOR_TYPE_SAMPLER, sampler_count },
            { VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, MAX_SHADER_RESOURCE_ACCELERATION_STRUCTURES }
        };

        VkDescriptorBindingFlags binding_flags[MAX_SHADER_BINDINGS];
        std::fill(binding_flags, binding_flags + MAX_SHADER_BINDINGS,
            VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT | VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT);

        const uint32_t binding_count = g_adapter.raytracing_support ? MAX_SHADER_BINDINGS : MAX_SHADER_BINDINGS - 1;

        VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags_info = {};
        binding_flags_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
        binding_flags_info.bindingCount = binding_count;
        binding_flags_info.pBindingFlags = binding_flags;

        VkDescriptorSetLayoutCreateInfo set_layout_info = {};
        set_layout_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        set_layout_info.pNext = &binding_flags_info;
        set_layout_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        set_layout_info.bindingCount = binding_count;
        set_layout_info.pBindings = bindings;

        result = RHI::vkCreateDescriptorSetLayout(g_logical_device, &set_layout_info, nullptr, &g_descriptor_set_layout);
        ensure(result == VK_SUCCESS);

        VkDescriptorPoolCreateInfo pool_info = {};
        pool_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        pool_info.maxSets = 1;
        pool_info.poolSizeCount = binding_count;
        pool_info.pPoolSizes = pool_sizes;

        result = RHI::vkCreateDescriptorPool(g_logical_device, &pool_info, nullptr, &g_descriptor_pool);
        ensure(result == VK_SUCCESS);

        VkDescriptorSetAllocateInfo alloc_info = {};
        alloc_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        alloc_info.descriptorPool = g_descriptor_pool;
        alloc_info.descriptorSetCount = 1;
        alloc_info.pSetLayouts = &g_descriptor_set_layout;

        result = RHI::vkAllocateDescriptorSets(g_logical_device, &alloc_info, &g_descriptor_set);
        ensure(result == VK_SUCCESS);

        VkPushConstantRange push_constant_range = {};
        push_constant_range.stageFlags = VK_SHADER_STAGE_ALL;
        push_constant_range.size = g_adapter.max_push_constant_size;

        VkPipelineLayoutCreateInfo pipeline_layout_info = {};
        pipeline_layout_info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        pipeline_layout_info.pSetLayouts = &g_descriptor_set_layout;
        pipeline_layout_info.setLayoutCount = 1;
        pipeline_layout_info.pushConstantRangeCount = 1;
        pipeline_layout_info.pPushConstantRanges = &push_constant_range;

        result = RHI::vkCreatePipelineLayout(g_logical_device, &pipeline_layout_info, nullptr, &g_pipeline_layout);
        ensure(result == VK_SUCCESS);
    }

    VulkanRHI::~VulkanRHI()
    {
        RHI::vkDeviceWaitIdle(g_logical_device);

        RHI::vkDestroyDescriptorPool(g_logical_device, g_descriptor_pool, nullptr);
        RHI::vkDestroyDescriptorSetLayout(g_logical_device, g_descriptor_set_layout, nullptr);
        RHI::vkDestroyPipelineLayout(g_logical_device, g_pipeline_layout, nullptr);

        vmaDestroyAllocator(g_memory_allocator);
        g_memory_allocator = nullptr;

        RHI::vkDestroyDevice(g_logical_device, nullptr);
        g_logical_device = VK_NULL_HANDLE;

#if VULKAN_VALIDATION_LAYER
        if (g_debug_messenger != VK_NULL_HANDLE)
        {
            RHI::vkDestroyDebugUtilsMessengerEXT(g_instance, g_debug_messenger, nullptr);
            g_debug_messenger = VK_NULL_HANDLE;
        }
#endif

        RHI::vkDestroyInstance(g_instance, nullptr);
        g_instance = VK_NULL_HANDLE;
        RHI::UnloadVulkanLibrary();
    }

    GPUAdapter VulkanRHI::GetAdapter() const
    {
        return g_adapter;
    }

    GPUQueue* VulkanRHI::GetQueue(GPUQueueType type)
    {
        switch (type)
        {
            case GPUQueueType::Compute:  return &compute_queue;
            case GPUQueueType::Transfer: return &transfer_queue;
            case GPUQueueType::Graphics:
            default:                     return &graphics_queue;
        }
    }

    GPUBuffer* VulkanRHI::CreateBuffer(const GPUBufferDesc& buffer_desc)
    {
        VulkanGPUBuffer* buffer = new VulkanGPUBuffer();

        VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        if (buffer_desc.flags & GPUBufferFlag::Vertex)                usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        if (buffer_desc.flags & GPUBufferFlag::Index)                 usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        if (buffer_desc.flags & GPUBufferFlag::Storage)               usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if (buffer_desc.flags & GPUBufferFlag::Uniform)               usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
        if (buffer_desc.flags & GPUBufferFlag::Indirect)              usage |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
        if (buffer_desc.flags & GPUBufferFlag::AccelerationStructure) usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
        if (g_adapter.raytracing_support)                             usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;

        buffer->size = buffer_desc.size;

        VkBufferCreateInfo buffer_info = {};
        buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buffer_info.size = buffer_desc.size;
        buffer_info.usage = usage;

        const uint32_t queue_families[] = { g_graphics_family, g_transfer_family };
        if (g_transfer_family != g_graphics_family)
        {
            buffer_info.sharingMode = VK_SHARING_MODE_CONCURRENT;
            buffer_info.queueFamilyIndexCount = 2;
            buffer_info.pQueueFamilyIndices = queue_families;
        }

        VmaAllocationCreateInfo alloc_info = {};
        alloc_info.usage = VMA_MEMORY_USAGE_AUTO;
        alloc_info.flags = GetAllocationFlags(buffer_desc.heap_type);
        SetMemoryPool(alloc_info, buffer_desc.pool);

        const VkDeviceSize alignment = (buffer_desc.flags & GPUBufferFlag::Storage) ? ACCELERATION_STRUCTURE_SCRATCH_ALIGNMENT : 1;

        VkResult result = vmaCreateBufferWithAlignment(g_memory_allocator, &buffer_info, &alloc_info, alignment, &buffer->buffer, &buffer->allocation, nullptr);
        ensure(result == VK_SUCCESS);

        VkBufferDeviceAddressInfo address_info = {};
        address_info.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
        address_info.buffer = buffer->buffer;
        buffer->virtual_address = RHI::vkGetBufferDeviceAddress(g_logical_device, &address_info);

        return buffer;
    }

    GPUTexture* VulkanRHI::CreateTexture(const GPUTextureDesc& texture_desc)
    {
        return CreateVulkanTexture(texture_desc);
    }

    GPUSampler* VulkanRHI::CreateSampler(const GPUSamplerDesc& sampler_desc)
    {
        VkSamplerCreateInfo sampler_info = {};
        sampler_info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        sampler_info.minFilter = sampler_desc.minFilter == GPUFilter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sampler_info.magFilter = sampler_desc.magFilter == GPUFilter::Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        sampler_info.mipmapMode = sampler_desc.mipFilter == GPUFilter::Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sampler_info.addressModeU = GetAddressMode(sampler_desc.addressU);
        sampler_info.addressModeV = GetAddressMode(sampler_desc.addressV);
        sampler_info.addressModeW = GetAddressMode(sampler_desc.addressW);
        sampler_info.mipLodBias = sampler_desc.mipLodBias;
        sampler_info.minLod = sampler_desc.minLod;
        sampler_info.maxLod = sampler_desc.maxLod;
        sampler_info.anisotropyEnable = sampler_desc.anisotropyEnable ? VK_TRUE : VK_FALSE;
        sampler_info.maxAnisotropy = sampler_desc.maxAnisotropy;
        sampler_info.compareEnable = sampler_desc.compareEnable ? VK_TRUE : VK_FALSE;
        sampler_info.compareOp = GetCompareOp(sampler_desc.compareOp);
        sampler_info.borderColor = GetBorderColor(sampler_desc.borderColor);

        VkSamplerReductionModeCreateInfo reduction_info = {};
        reduction_info.sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO;
        reduction_info.reductionMode = GetReductionMode(sampler_desc.reductionMode);
        sampler_info.pNext = &reduction_info;

        VulkanGPUSampler* vk_sampler = new VulkanGPUSampler();
        VkResult result = RHI::vkCreateSampler(g_logical_device, &sampler_info, nullptr, &vk_sampler->sampler);
        ensure(result == VK_SUCCESS);

        return vk_sampler;
    }

    GPUGraphicsPipeline* VulkanRHI::CreateGraphicsPipeline(const GPUGraphicsPipelineDesc& pipeline_desc)
    {
        VulkanGPUGraphicsPipeline* graphics_pipeline = new VulkanGPUGraphicsPipeline();

        const VulkanGPUShader* vertex_shader = static_cast<const VulkanGPUShader*>(pipeline_desc.vertex_shader);
        const VulkanGPUShader* fragment_shader = static_cast<const VulkanGPUShader*>(pipeline_desc.fragment_shader);

        VkPipelineShaderStageCreateInfo stages[2] = {};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vertex_shader->module;
        stages[0].pName = "VSMain";

        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = fragment_shader->module;
        stages[1].pName = "PSMain";

        VkPipelineVertexInputStateCreateInfo vertex_input = {};
        vertex_input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;

        VkPipelineInputAssemblyStateCreateInfo input_assembly = {};
        input_assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        input_assembly.topology = GetNativeTopology(pipeline_desc.topology);

        const VkDynamicState dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
        VkPipelineDynamicStateCreateInfo dynamic_state = {};
        dynamic_state.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamic_state.dynamicStateCount = static_cast<uint32_t>(std::size(dynamic_states));
        dynamic_state.pDynamicStates = dynamic_states;

        VkPipelineViewportStateCreateInfo viewport_state = {};
        viewport_state.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewport_state.viewportCount = 1;
        viewport_state.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rasterization = {};
        rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rasterization.cullMode = GetNativeCullMode(pipeline_desc.cull_mode);
        rasterization.frontFace = GetNativeFrontFace(pipeline_desc.front_face);
        rasterization.polygonMode = GetNativePolygonMode(pipeline_desc.polygon_mode);
        rasterization.lineWidth = 1.0f;

        VkPipelineMultisampleStateCreateInfo multisample = {};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineDepthStencilStateCreateInfo depth_stencil = {};
        depth_stencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        depth_stencil.depthTestEnable = pipeline_desc.depth_test_enable;
        depth_stencil.depthWriteEnable = pipeline_desc.depth_write_enable;
        depth_stencil.depthCompareOp = GetNativeCompareOp(pipeline_desc.depth_compare_op);

        VkPipelineColorBlendAttachmentState blend_attachments[MAX_COLOR_ATTACHMENT_COUNT] = {};
        for (uint32_t index = 0; index < pipeline_desc.color_format_count; ++index)
        {
            const GPUColorBlend& blend = pipeline_desc.color_blends[index];
            blend_attachments[index].blendEnable = blend.blend_enable;
            blend_attachments[index].srcColorBlendFactor = GetNativeBlendFactor(blend.src_blend_factor_color);
            blend_attachments[index].dstColorBlendFactor = GetNativeBlendFactor(blend.dst_blend_factor_color);
            blend_attachments[index].colorBlendOp = GetNativeBlendOp(blend.blend_op_color);
            blend_attachments[index].srcAlphaBlendFactor = GetNativeBlendFactor(blend.src_blend_factor_alpha);
            blend_attachments[index].dstAlphaBlendFactor = GetNativeBlendFactor(blend.dst_blend_factor_alpha);
            blend_attachments[index].alphaBlendOp = GetNativeBlendOp(blend.blend_op_alpha);
            blend_attachments[index].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        }

        VkPipelineColorBlendStateCreateInfo color_blend = {};
        color_blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        color_blend.attachmentCount = pipeline_desc.color_format_count;
        color_blend.pAttachments = blend_attachments;

        VkFormat color_formats[MAX_COLOR_ATTACHMENT_COUNT] = {};
        for (uint32_t index = 0; index < pipeline_desc.color_format_count; ++index)
        {
            color_formats[index] = GetVkFormat(pipeline_desc.color_formats[index]);
        }

        VkPipelineRenderingCreateInfo rendering_info = {};
        rendering_info.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        rendering_info.colorAttachmentCount = pipeline_desc.color_format_count;
        rendering_info.pColorAttachmentFormats = color_formats;
        rendering_info.depthAttachmentFormat = GetVkFormat(pipeline_desc.depth_format);

        VkGraphicsPipelineCreateInfo pipeline_info = {};
        pipeline_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        pipeline_info.pNext = &rendering_info;
        pipeline_info.stageCount = 2;
        pipeline_info.pStages = stages;
        pipeline_info.pVertexInputState = &vertex_input;
        pipeline_info.pInputAssemblyState = &input_assembly;
        pipeline_info.pViewportState = &viewport_state;
        pipeline_info.pRasterizationState = &rasterization;
        pipeline_info.pMultisampleState = &multisample;
        pipeline_info.pDepthStencilState = &depth_stencil;
        pipeline_info.pColorBlendState = &color_blend;
        pipeline_info.pDynamicState = &dynamic_state;
        pipeline_info.layout = g_pipeline_layout;

        VkResult result = RHI::vkCreateGraphicsPipelines(g_logical_device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &graphics_pipeline->pipeline);
        ensure(result == VK_SUCCESS);

        return graphics_pipeline;
    }

    GPUComputePipeline* VulkanRHI::CreateComputePipeline(const GPUComputePipelineDesc& pipeline_desc)
    {
        VulkanGPUComputePipeline* compute_pipeline = new VulkanGPUComputePipeline();
        const VulkanGPUShader* compute_shader = static_cast<const VulkanGPUShader*>(pipeline_desc.compute_shader);

        VkPipelineShaderStageCreateInfo stage_info = {};
        stage_info.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stage_info.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        stage_info.module = compute_shader->module;
        stage_info.pName = "CSMain";

        VkComputePipelineCreateInfo pipeline_info = {};
        pipeline_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipeline_info.stage = stage_info;
        pipeline_info.layout = g_pipeline_layout;

        VkResult result = RHI::vkCreateComputePipelines(g_logical_device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &compute_pipeline->pipeline);
        ensure(result == VK_SUCCESS);

        return compute_pipeline;
    }

    GPUShader* VulkanRHI::CreateShader(const GPUShaderDesc& shader_desc)
    {
        VulkanGPUShader* native_shader = new VulkanGPUShader();

        VkShaderModuleCreateInfo module_info = {};
        module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        module_info.codeSize = shader_desc.bytecode_size;
        module_info.pCode = static_cast<const uint32_t*>(shader_desc.bytecode);

        VkResult result = RHI::vkCreateShaderModule(g_logical_device, &module_info, nullptr, &native_shader->module);
        ensure(result == VK_SUCCESS);

        if (shader_desc.stage_flag == GPUShaderStageFlag::Fragment)     native_shader->stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        else if (shader_desc.stage_flag == GPUShaderStageFlag::Compute) native_shader->stage = VK_SHADER_STAGE_COMPUTE_BIT;
        else                                                            native_shader->stage = VK_SHADER_STAGE_VERTEX_BIT;

        return native_shader;
    }

    GPUSwapchain* VulkanRHI::CreateSwapchain(const GPUSwapchainDesc& desc)
    {
        VulkanGPUSwapchain* swapchain = new VulkanGPUSwapchain();
        swapchain->format = desc.backbuffer_format;
        swapchain->max_frames_in_flight = std::max(1u, desc.max_frames_in_flight);

#if defined(_WIN32)
        const bool has_window = desc.window_platform.hwnd != nullptr;
#elif defined(__linux__)
        const bool has_window = desc.window_platform.window != 0;
#else
        const bool has_window = false;
#endif

        const uint32_t desired_image_count = std::max(1u, desc.backbuffer_count);

        if (!has_window)
        {
            swapchain->extent = { desc.backbuffer_width, desc.backbuffer_height };
            swapchain->textures.resize(desired_image_count);

            GPUTextureDesc tex_desc = {};
            tex_desc.format = swapchain->format;
            tex_desc.flags = GPUTextureFlag::RenderTarget | GPUTextureFlag::TransferSrc | GPUTextureFlag::TransferDst;
            tex_desc.dimension = GPUTextureDimension::Texture2D;
            tex_desc.width = swapchain->extent.width;
            tex_desc.height = swapchain->extent.height;

            for (uint32_t index = 0; index < desired_image_count; ++index)
            {
                swapchain->textures[index] = CreateVulkanTexture(tex_desc);
            }

            return swapchain;
        }

#if defined(_WIN32)
        VkResult surface_result = CreateSurfaceWin32(g_instance, &swapchain->surface, desc.window_platform.hwnd, GetModuleHandle(nullptr));
        ensure(surface_result == VK_SUCCESS);
#elif defined(__linux__)
        VkResult surface_result = CreateSurfaceX11(g_instance, &swapchain->surface, desc.window_platform.display, reinterpret_cast<void*>(static_cast<uintptr_t>(desc.window_platform.window)));
        ensure(surface_result == VK_SUCCESS);
#endif

        uint32_t presentation_supported = 0U;
        RHI::vkGetPhysicalDeviceSurfaceSupportKHR(g_physical_device, g_graphics_family, swapchain->surface, &presentation_supported);
        ensure(presentation_supported != 0U);

        swapchain->present_mode = ResolvePresentMode(swapchain->surface, desc.present_mode);
        swapchain->textures.resize(desired_image_count, nullptr);
        swapchain->ResizeBackBuffers(desc.backbuffer_width, desc.backbuffer_height);

        return swapchain;
    }

    GPUCommandAllocator* VulkanRHI::CreateCommandAllocator(GPUQueueType queue_type)
    {
        VulkanGPUCommandAllocator* allocator = new VulkanGPUCommandAllocator();
        allocator->queue_type = queue_type;

        VkCommandPoolCreateInfo pool_info = {};
        pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pool_info.queueFamilyIndex = GetQueueFamily(queue_type);

        VkResult result = RHI::vkCreateCommandPool(g_logical_device, &pool_info, nullptr, &allocator->pool);
        ensure(result == VK_SUCCESS);

        return allocator;
    }

    GPUCommandList* VulkanRHI::CreateCommandList(GPUCommandAllocator* allocator)
    {
        VulkanGPUCommandAllocator* vk_allocator = static_cast<VulkanGPUCommandAllocator*>(allocator);
        VulkanGPUCommandList* command_list = new VulkanGPUCommandList();
        command_list->owner_pool = vk_allocator->pool;
        command_list->queue_type = vk_allocator->queue_type;

        VkCommandBufferAllocateInfo alloc_info = {};
        alloc_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        alloc_info.commandPool = vk_allocator->pool;
        alloc_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        alloc_info.commandBufferCount = 1;

        VkResult result = RHI::vkAllocateCommandBuffers(g_logical_device, &alloc_info, &command_list->command_buffer);
        ensure(result == VK_SUCCESS);

        return command_list;
    }

    GPUSemaphore* VulkanRHI::CreateSemaphore(uint64_t initial_value)
    {
        VulkanGPUSemaphore* semaphore = new VulkanGPUSemaphore();

        VkSemaphoreTypeCreateInfo type_info = {};
        type_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
        type_info.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        type_info.initialValue = initial_value;

        VkSemaphoreCreateInfo create_info = {};
        create_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        create_info.pNext = &type_info;

        VkResult result = RHI::vkCreateSemaphore(g_logical_device, &create_info, nullptr, &semaphore->semaphore);
        ensure(result == VK_SUCCESS);

        return semaphore;
    }

    GPUMemoryPool* VulkanRHI::CreateMemoryPool(const GPUMemoryPoolDesc& desc)
    {
        VulkanGPUMemoryPool* memory_pool = new VulkanGPUMemoryPool();

        VkBufferCreateInfo buffer_info = {};
        buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        buffer_info.size = 1;
        buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

        if (g_adapter.raytracing_support)
        {
            buffer_info.usage |= VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
        }

        VmaAllocationCreateInfo alloc_info = {};
        alloc_info.usage = VMA_MEMORY_USAGE_AUTO;
        alloc_info.flags = GetAllocationFlags(desc.heap_type);

        VmaPoolCreateInfo pool_info = {};
        VkResult result = vmaFindMemoryTypeIndexForBufferInfo(g_memory_allocator, &buffer_info, &alloc_info, &pool_info.memoryTypeIndex);
        ensure(result == VK_SUCCESS);

        result = vmaCreatePool(g_memory_allocator, &pool_info, &memory_pool->pool);
        ensure(result == VK_SUCCESS);

        memory_pool->dedicated = desc.dedicated;
        return memory_pool;
    }

    GPUQueryPool* VulkanRHI::CreateQueryPool(uint32_t count)
    {
        VulkanGPUQueryPool* query_pool = new VulkanGPUQueryPool();

        VkQueryPoolCreateInfo create_info = {};
        create_info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
        create_info.queryType = VK_QUERY_TYPE_TIMESTAMP;
        create_info.queryCount = count;

        VkResult result = RHI::vkCreateQueryPool(g_logical_device, &create_info, nullptr, &query_pool->pool);
        ensure(result == VK_SUCCESS);

        RHI::vkResetQueryPool(g_logical_device, query_pool->pool, 0, count);
        return query_pool;
    }

    uint64_t VulkanRHI::GetMemoryPoolUsage(const GPUMemoryPool* pool) const
    {
        VmaStatistics statistics = {};
        vmaGetPoolStatistics(g_memory_allocator, static_cast<const VulkanGPUMemoryPool*>(pool)->pool, &statistics);
        return statistics.allocationBytes;
    }

    GPUAccelerationStructureBuilder* VulkanRHI::CreateAccelerationStructureBuilder(GPUAccelerationStructureType type)
    {
        return new VulkanGPUAccelerationStructureBuilder(type);
    }

    GPUAccelerationStructure* VulkanRHI::CreateAccelerationStructure(GPUAccelerationStructureType type, GPUBuffer* buffer)
    {
        VulkanGPUAccelerationStructure* as = new VulkanGPUAccelerationStructure();

        VkAccelerationStructureCreateInfoKHR create_info = {};
        create_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
        create_info.buffer = static_cast<VulkanGPUBuffer*>(buffer)->buffer;
        create_info.size = static_cast<VulkanGPUBuffer*>(buffer)->size;
        create_info.type = type == GPUAccelerationStructureType::TopLevel
            ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR
            : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;

        VkResult result = RHI::vkCreateAccelerationStructureKHR(g_logical_device, &create_info, nullptr, &as->acceleration_structure);
        ensure(result == VK_SUCCESS);

        VkAccelerationStructureDeviceAddressInfoKHR address_info = {};
        address_info.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
        address_info.accelerationStructure = as->acceleration_structure;
        as->address = RHI::vkGetAccelerationStructureDeviceAddressKHR(g_logical_device, &address_info);

        return as;
    }

    void VulkanRHI::WriteAccelerationStructureInstance(void* destination, const GPUAccelerationStructureInstance& instance)
    {
        static_assert(sizeof(VkAccelerationStructureInstanceKHR) == ACCELERATION_STRUCTURE_INSTANCE_SIZE);

        VkAccelerationStructureInstanceKHR native_instance = {};
        std::memcpy(native_instance.transform.matrix, instance.transform, sizeof(native_instance.transform.matrix));
        native_instance.instanceCustomIndex = instance.custom_index;
        native_instance.mask = 0xFF;
        native_instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        native_instance.accelerationStructureReference = static_cast<const VulkanGPUAccelerationStructure*>(instance.blas)->address;

        std::memcpy(destination, &native_instance, sizeof(native_instance));
    }

    void VulkanRHI::SetTexture(uint32_t index, const GPUTexture* texture, uint32_t mip)
    {
        const VulkanGPUTexture* vulkan_texture = static_cast<const VulkanGPUTexture*>(texture);

        VkDescriptorImageInfo image_info = {};
        image_info.imageView = vulkan_texture->GetSRV(mip);
        image_info.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = g_descriptor_set;
        write.dstBinding = BINDING_SAMPLED_IMAGES;
        write.dstArrayElement = index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        write.pImageInfo = &image_info;

        RHI::vkUpdateDescriptorSets(g_logical_device, 1, &write, 0, nullptr);
    }

    void VulkanRHI::SetRWTexture(uint32_t index, const GPUTexture* texture, uint32_t mip)
    {
        const VulkanGPUTexture* vulkan_texture = static_cast<const VulkanGPUTexture*>(texture);

        VkDescriptorImageInfo image_info = {};
        image_info.imageView = vulkan_texture->uavs[mip];
        image_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = g_descriptor_set;
        write.dstBinding = BINDING_STORAGE_IMAGES;
        write.dstArrayElement = index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        write.pImageInfo = &image_info;

        RHI::vkUpdateDescriptorSets(g_logical_device, 1, &write, 0, nullptr);
    }

    void VulkanRHI::SetSampler(uint32_t index, const GPUSampler* sampler)
    {
        VkDescriptorImageInfo image_info = {};
        image_info.sampler = static_cast<const VulkanGPUSampler*>(sampler)->sampler;

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = g_descriptor_set;
        write.dstBinding = BINDING_SAMPLERS;
        write.dstArrayElement = index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        write.pImageInfo = &image_info;

        RHI::vkUpdateDescriptorSets(g_logical_device, 1, &write, 0, nullptr);
    }

    void VulkanRHI::SetAccelerationStructure(uint32_t index, const GPUAccelerationStructure* acceleration_structure)
    {
        VkWriteDescriptorSetAccelerationStructureKHR as_info = {};
        as_info.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
        as_info.accelerationStructureCount = 1;
        as_info.pAccelerationStructures = &static_cast<const VulkanGPUAccelerationStructure*>(acceleration_structure)->acceleration_structure;

        VkWriteDescriptorSet write = {};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.pNext = &as_info;
        write.dstSet = g_descriptor_set;
        write.dstBinding = BINDING_ACCELERATION_STRUCTURES;
        write.dstArrayElement = index;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;

        RHI::vkUpdateDescriptorSets(g_logical_device, 1, &write, 0, nullptr);
    }

    bool VulkanRHI::WaitSemaphores(const GPUSemaphore* const* semaphores, const uint64_t* values, uint32_t count, bool wait_all, uint64_t timeout_ns) const
    {
        if (count == 0)
        {
            return true;
        }

        constexpr uint32_t StackCapacity = 16;
        VkSemaphore stack_semaphores[StackCapacity];
        std::vector<VkSemaphore> heap_semaphores;
        VkSemaphore* native_semaphores = stack_semaphores;
        if (count > StackCapacity)
        {
            heap_semaphores.resize(count);
            native_semaphores = heap_semaphores.data();
        }

        for (uint32_t index = 0; index < count; ++index)
        {
            native_semaphores[index] = static_cast<const VulkanGPUSemaphore*>(semaphores[index])->semaphore;
        }

        VkSemaphoreWaitInfo wait_info = {};
        wait_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        wait_info.flags = wait_all ? 0 : VK_SEMAPHORE_WAIT_ANY_BIT;
        wait_info.semaphoreCount = count;
        wait_info.pSemaphores = native_semaphores;
        wait_info.pValues = values;

        VkResult result = RHI::vkWaitSemaphores(g_logical_device, &wait_info, timeout_ns);
        return result == VK_SUCCESS;
    }

    void VulkanRHI::WaitIdle()
    {
        RHI::vkDeviceWaitIdle(g_logical_device);
    }
}

#endif
