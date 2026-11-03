#include "Common/RHI.h"

#include <stdexcept>
#include <Module.h>

#if RK_RHI_VULKAN
    #include <VulkanRHIModule.h>
#endif
#if RK_RHI_D3D12
    #include <D3D12RHIModule.h>
#endif

static RHI::IRHI* s_rhi = nullptr;
static RHI::GPUDriver g_driver = RHI::GPUDriver::Unknown;

static uint64_t s_frame_counter = 0;

RHI::IRHI* RHI::GetRHI()
{
    return s_rhi;
}

void RHI::SetRHI(IRHI* rhi)
{
    s_rhi = rhi;
}

uint64_t RHI::GetFrameCounter()
{
    return s_frame_counter;
}

void RHI::SetFrameCounter(uint64_t frame_counter)
{
    s_frame_counter = frame_counter;
}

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
        case GPUDriver::Vulkan: s_rhi = ::CreateVulkanRHI(); break;
#endif
#if RK_RHI_D3D12
        case GPUDriver::Direct3D12: s_rhi = ::CreateD3D12RHI(); break;
#endif
        default: break;
    }
    g_driver = driver;
}

void RHI::Shutdown()
{
    if (s_rhi)
    {
        s_rhi->WaitIdle();
        delete s_rhi;
        s_rhi = nullptr;
    }
    s_frame_counter = 0;
    g_driver = GPUDriver::Unknown;
}
