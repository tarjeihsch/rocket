#if RK_RHI_VULKAN && RK_PLATFORM_LINUX

#include "VulkanSurface.h"

#include <X11/Xlib.h>
#include <vulkan/vulkan_xlib.h>

namespace RHI
{
    const char* GetSurfaceExtensionName()
    {
        return VK_KHR_XLIB_SURFACE_EXTENSION_NAME;
    }

    bool HasWindow(const GPUWindowPlatform& platform)
    {
        return platform.window != 0;
    }

    VkResult CreateSurface(VkInstance instance, const GPUWindowPlatform& platform, VkSurfaceKHR* surface)
    {
        VkXlibSurfaceCreateInfoKHR info = {};
        info.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
        info.dpy = reinterpret_cast<Display*>(platform.display);
        info.window = static_cast<Window>(platform.window);

        auto fun = reinterpret_cast<PFN_vkCreateXlibSurfaceKHR>(vkGetInstanceProcAddr(instance, "vkCreateXlibSurfaceKHR"));
        return fun != nullptr ? fun(instance, &info, nullptr, surface) : VK_ERROR_EXTENSION_NOT_PRESENT;
    }
}

#endif
