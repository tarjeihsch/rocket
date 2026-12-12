#pragma once

#include <Assertion.h>
#include <vulkan/vulkan.h>

#define VMA_ASSERT(expr) ensure(expr)
#include <vma/vk_mem_alloc.h>

namespace RHI
{
    extern PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
    extern PFN_vkEnumerateInstanceExtensionProperties vkEnumerateInstanceExtensionProperties;
    extern PFN_vkEnumerateInstanceLayerProperties vkEnumerateInstanceLayerProperties;
    extern PFN_vkCreateInstance vkCreateInstance;
    extern PFN_vkDestroyInstance vkDestroyInstance;
    extern PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices;
    extern PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties;
    extern PFN_vkGetPhysicalDeviceProperties2 vkGetPhysicalDeviceProperties2;
    extern PFN_vkGetPhysicalDeviceFeatures2 vkGetPhysicalDeviceFeatures2;
    extern PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties;
    extern PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties;
    extern PFN_vkGetPhysicalDeviceMemoryProperties2 vkGetPhysicalDeviceMemoryProperties2;
    extern PFN_vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceFormatProperties;
    extern PFN_vkGetPhysicalDeviceImageFormatProperties vkGetPhysicalDeviceImageFormatProperties;
    extern PFN_vkEnumerateDeviceExtensionProperties vkEnumerateDeviceExtensionProperties;
    extern PFN_vkCreateDevice vkCreateDevice;
    extern PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr;
    extern PFN_vkDestroySurfaceKHR vkDestroySurfaceKHR;
    extern PFN_vkGetPhysicalDeviceSurfaceSupportKHR vkGetPhysicalDeviceSurfaceSupportKHR;
    extern PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR vkGetPhysicalDeviceSurfaceCapabilitiesKHR;
    extern PFN_vkGetPhysicalDeviceSurfaceFormatsKHR vkGetPhysicalDeviceSurfaceFormatsKHR;
    extern PFN_vkGetPhysicalDeviceSurfacePresentModesKHR vkGetPhysicalDeviceSurfacePresentModesKHR;
    extern PFN_vkCreateDebugUtilsMessengerEXT vkCreateDebugUtilsMessengerEXT;
    extern PFN_vkDestroyDebugUtilsMessengerEXT vkDestroyDebugUtilsMessengerEXT;
    extern PFN_vkDestroyDevice vkDestroyDevice;
    extern PFN_vkDeviceWaitIdle vkDeviceWaitIdle;
    extern PFN_vkGetDeviceQueue vkGetDeviceQueue;
    extern PFN_vkQueueSubmit2 vkQueueSubmit2;
    extern PFN_vkQueueWaitIdle vkQueueWaitIdle;
    extern PFN_vkQueuePresentKHR vkQueuePresentKHR;
    extern PFN_vkAllocateMemory vkAllocateMemory;
    extern PFN_vkFreeMemory vkFreeMemory;
    extern PFN_vkMapMemory vkMapMemory;
    extern PFN_vkUnmapMemory vkUnmapMemory;
    extern PFN_vkFlushMappedMemoryRanges vkFlushMappedMemoryRanges;
    extern PFN_vkInvalidateMappedMemoryRanges vkInvalidateMappedMemoryRanges;
    extern PFN_vkBindBufferMemory vkBindBufferMemory;
    extern PFN_vkBindBufferMemory2 vkBindBufferMemory2;
    extern PFN_vkBindImageMemory vkBindImageMemory;
    extern PFN_vkBindImageMemory2 vkBindImageMemory2;
    extern PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements;
    extern PFN_vkGetBufferMemoryRequirements2 vkGetBufferMemoryRequirements2;
    extern PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements;
    extern PFN_vkGetImageMemoryRequirements2 vkGetImageMemoryRequirements2;
    extern PFN_vkGetDeviceBufferMemoryRequirements vkGetDeviceBufferMemoryRequirements;
    extern PFN_vkGetDeviceImageMemoryRequirements vkGetDeviceImageMemoryRequirements;
    extern PFN_vkCreateBuffer vkCreateBuffer;
    extern PFN_vkDestroyBuffer vkDestroyBuffer;
    extern PFN_vkGetBufferDeviceAddress vkGetBufferDeviceAddress;
    extern PFN_vkCreateImage vkCreateImage;
    extern PFN_vkDestroyImage vkDestroyImage;
    extern PFN_vkCreateImageView vkCreateImageView;
    extern PFN_vkDestroyImageView vkDestroyImageView;
    extern PFN_vkCreateSampler vkCreateSampler;
    extern PFN_vkDestroySampler vkDestroySampler;
    extern PFN_vkCreateShaderModule vkCreateShaderModule;
    extern PFN_vkDestroyShaderModule vkDestroyShaderModule;
    extern PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines;
    extern PFN_vkCreateComputePipelines vkCreateComputePipelines;
    extern PFN_vkDestroyPipeline vkDestroyPipeline;
    extern PFN_vkCreatePipelineLayout vkCreatePipelineLayout;
    extern PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout;
    extern PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout;
    extern PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout;
    extern PFN_vkCreateDescriptorPool vkCreateDescriptorPool;
    extern PFN_vkDestroyDescriptorPool vkDestroyDescriptorPool;
    extern PFN_vkAllocateDescriptorSets vkAllocateDescriptorSets;
    extern PFN_vkFreeDescriptorSets vkFreeDescriptorSets;
    extern PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets;
    extern PFN_vkCreateSwapchainKHR vkCreateSwapchainKHR;
    extern PFN_vkDestroySwapchainKHR vkDestroySwapchainKHR;
    extern PFN_vkGetSwapchainImagesKHR vkGetSwapchainImagesKHR;
    extern PFN_vkAcquireNextImageKHR vkAcquireNextImageKHR;
    extern PFN_vkCreateCommandPool vkCreateCommandPool;
    extern PFN_vkDestroyCommandPool vkDestroyCommandPool;
    extern PFN_vkResetCommandPool vkResetCommandPool;
    extern PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers;
    extern PFN_vkFreeCommandBuffers vkFreeCommandBuffers;
    extern PFN_vkBeginCommandBuffer vkBeginCommandBuffer;
    extern PFN_vkEndCommandBuffer vkEndCommandBuffer;
    extern PFN_vkCmdBeginRendering vkCmdBeginRendering;
    extern PFN_vkCmdEndRendering vkCmdEndRendering;
    extern PFN_vkCmdBindPipeline vkCmdBindPipeline;
    extern PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets;
    extern PFN_vkCmdSetViewport vkCmdSetViewport;
    extern PFN_vkCmdSetScissor vkCmdSetScissor;
    extern PFN_vkCmdPushConstants vkCmdPushConstants;
    extern PFN_vkCmdDraw vkCmdDraw;
    extern PFN_vkCmdDrawIndexed vkCmdDrawIndexed;
    extern PFN_vkCmdDrawIndirect vkCmdDrawIndirect;
    extern PFN_vkCmdDrawIndexedIndirect vkCmdDrawIndexedIndirect;
    extern PFN_vkCmdDrawIndexedIndirectCount vkCmdDrawIndexedIndirectCount;
    extern PFN_vkCmdBindIndexBuffer vkCmdBindIndexBuffer;
    extern PFN_vkCmdFillBuffer vkCmdFillBuffer;
    extern PFN_vkCmdDispatch vkCmdDispatch;
    extern PFN_vkCmdDispatchIndirect vkCmdDispatchIndirect;
    extern PFN_vkCmdCopyBuffer vkCmdCopyBuffer;
    extern PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage;
    extern PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer;
    extern PFN_vkCmdCopyImage vkCmdCopyImage;
    extern PFN_vkCmdCopyBuffer2 vkCmdCopyBuffer2;
    extern PFN_vkCmdBlitImage2 vkCmdBlitImage2;
    extern PFN_vkCmdCopyBufferToImage2 vkCmdCopyBufferToImage2;
    extern PFN_vkCmdCopyImageToBuffer2 vkCmdCopyImageToBuffer2;
    extern PFN_vkCmdPipelineBarrier2 vkCmdPipelineBarrier2;
    extern PFN_vkCreateAccelerationStructureKHR vkCreateAccelerationStructureKHR;
    extern PFN_vkDestroyAccelerationStructureKHR vkDestroyAccelerationStructureKHR;
    extern PFN_vkGetAccelerationStructureBuildSizesKHR vkGetAccelerationStructureBuildSizesKHR;
    extern PFN_vkGetAccelerationStructureDeviceAddressKHR vkGetAccelerationStructureDeviceAddressKHR;
    extern PFN_vkCmdBuildAccelerationStructuresKHR vkCmdBuildAccelerationStructuresKHR;
    extern PFN_vkCreateSemaphore vkCreateSemaphore;
    extern PFN_vkDestroySemaphore vkDestroySemaphore;
    extern PFN_vkWaitSemaphores vkWaitSemaphores;
    extern PFN_vkSignalSemaphore vkSignalSemaphore;
    extern PFN_vkGetSemaphoreCounterValue vkGetSemaphoreCounterValue;
    extern PFN_vkSetDebugUtilsObjectNameEXT vkSetDebugUtilsObjectNameEXT;
    extern PFN_vkCmdBeginDebugUtilsLabelEXT vkCmdBeginDebugUtilsLabelEXT;
    extern PFN_vkCmdEndDebugUtilsLabelEXT vkCmdEndDebugUtilsLabelEXT;

    void LoadVulkanLibrary();
    void UnloadVulkanLibrary();

    void LoadVulkanGlobals();
    void LoadVulkanInstance(VkInstance instance);
    void LoadVulkanDevice(VkDevice device);
}
