#pragma once

#include "Common/RHITypes.h"
#include "VulkanLoader.h"

namespace RHI
{
    // The instance extension the window system's surfaces need.
    const char* GetSurfaceExtensionName();

    bool HasWindow(const GPUWindowPlatform& platform);

    VkResult CreateSurface(VkInstance instance, const GPUWindowPlatform& platform, VkSurfaceKHR* surface);
}
