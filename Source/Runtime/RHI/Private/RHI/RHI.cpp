#include "Common/RHI.h"

#include <stdexcept>
#include <Module.h>

#if RK_RHI_VULKAN
    #include <VulkanRHIModule.h>
#endif
#if RK_RHI_D3D12
    #include <D3D12RHIModule.h>
#endif

RHI::IRHI* RHI::g_rhi = nullptr;
static RHI::GPUDriver g_driver = RHI::GPUDriver::Unknown;

uint64_t RHI::g_frame_counter = 0;

bool RHI::IsDriverAvailable(GPUDriver driver)
{
    switch (driver)
    {
#if RK_RHI_VULKAN
        case GPUDriver::Vulkan: return true;
#endif
#if RK_RHI_D3D12
        case GPUDriver::Direct3D12: return true;
#endif
        default: return false;
    }
}

RHI::GPUDriver RHI::GetDriver()
{
    return g_driver;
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
#if RK_RHI_D3D12
        case GPUDriver::Direct3D12: g_rhi = ::CreateD3D12RHI(); break;
#endif
        default: break;
    }
    g_driver = driver;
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
    g_driver = GPUDriver::Unknown;
}
