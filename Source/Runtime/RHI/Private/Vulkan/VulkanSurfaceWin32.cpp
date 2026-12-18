#if RK_RHI_VULKAN && RK_PLATFORM_WINDOWS

#include "VulkanSurface.h"

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <vulkan/vulkan_win32.h>

namespace RHI
{
    const char* GetSurfaceExtensionName()
    {
        return VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
    }

    bool HasWindow(const GPUWindowPlatform& platform)
    {
        return platform.hwnd != nullptr;
    }

    VkResult CreateSurface(VkInstance instance, const GPUWindowPlatform& platform, VkSurfaceKHR* surface)
    {
        VkWin32SurfaceCreateInfoKHR surface_info = {};
        surface_info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
        surface_info.hwnd = static_cast<HWND>(platform.hwnd);
        surface_info.hinstance = GetModuleHandle(nullptr);

        auto fun = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(vkGetInstanceProcAddr(instance, "vkCreateWin32SurfaceKHR"));
        return fun != nullptr ? fun(instance, &surface_info, nullptr, surface) : VK_ERROR_EXTENSION_NOT_PRESENT;
    }
}

#endif
