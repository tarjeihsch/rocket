#include "Common/RHI.h"

#include <stdexcept>
#include <Module.h>

#if RK_RHI_VULKAN
    #include <VulkanRHIModule.h>
#endif

RHI::IRHI* RHI::g_rhi = nullptr;

uint64_t RHI::g_frame_counter = 0;

bool RHI::IsDriverAvailable(GPUDriver driver)
{
    switch (driver)
    {
#if RK_RHI_VULKAN
        case GPUDriver::Vulkan: return true;
#endif
        default: return false;
    }
}

void RHI::Initialize(GPUDriver driver)
{
    if (!IsDriverAvailable(driver))
    {
        throw std::invalid_argument("Requested RHI backend was not built");
    }

    Shutdown();

    switch (driver)
    {
#if RK_RHI_VULKAN
        case GPUDriver::Vulkan: g_rhi = ::CreateVulkanRHI(); break;
#endif
        default: break;
    }
}

void RHI::Shutdown()
{
    if (g_rhi)
    {
        g_rhi->WaitIdle();
        delete g_rhi;
        g_rhi = nullptr;
    }
    g_frame_counter = 0;
}