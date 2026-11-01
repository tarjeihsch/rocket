#undef NDEBUG

#include <Common/RHI.h>

#include <cassert>
#include <cstring>
#include <memory>
#include <stdexcept>

int main()
{
    assert(RHI::GetDriver() == RHI::GPUDriver::Unknown);
    assert(!RHI::IsDriverAvailable(RHI::GPUDriver::Unknown));
    try
    {
        RHI::Initialize(RHI::GPUDriver::Unknown);
        assert(false);
    }
    catch (const std::invalid_argument&)
    {
        assert(RHI::GetRHI() == nullptr);
    }

    for (const auto driver : { RHI::GPUDriver::Vulkan, RHI::GPUDriver::Direct3D12 })
    {
        if (!RHI::IsDriverAvailable(driver))
        {
            continue;
        }
        RHI::Initialize(driver);
        assert(RHI::GetDriver() == driver);
        {
            RHI::IRHI* rhi = RHI::GetRHI();
            std::unique_ptr<RHI::GPUBuffer> source(rhi->CreateBuffer(RHI::GPUBufferDesc::UploadBuffer(256)));
            std::unique_ptr<RHI::GPUBuffer> destination(rhi->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(256)));
            std::unique_ptr<RHI::GPUFence> fence(rhi->CreateFence());
            std::unique_ptr<RHI::GPUCommandList> commands(rhi->CreateCommandList({ RHI::GPUQueueFlag::Transfer }));
            assert(source->GetVirtualAddress() != 0);
            assert(fence->GetCompletedValue() == 0);
            const uint32_t expected = 0x12345678;
            std::memcpy(source->Lock(), &expected, sizeof(expected));
            source->Unlock();
            commands->Begin();
            commands->CopyBufferToBuffer(source.get(), destination.get(), sizeof(expected), 0, 0);
            commands->End();
            rhi->Submit(commands.get(), fence.get(), 1);
            fence->Wait(1);
            assert(fence->GetCompletedValue() >= 1);
            uint32_t actual = 0;
            std::memcpy(&actual, destination->Lock(), sizeof(actual));
            destination->Unlock();
            assert(actual == expected);

            commands->Begin();
            commands->CopyBufferToBuffer(source.get(), destination.get(), sizeof(expected), 0, 0);
            commands->End();
            rhi->Wait(RHI::GPUQueueFlag::Transfer, fence.get(), 1);
            rhi->SubmitImmediate(commands.get());
            std::memcpy(&actual, destination->Lock(), sizeof(actual));
            destination->Unlock();
            assert(actual == expected);
        }
        RHI::Shutdown();
        RHI::Initialize(driver);
        assert(RHI::GetRHI() != nullptr);
        std::unique_ptr<RHI::GPUFence> fence(RHI::GetRHI()->CreateFence());
        assert(fence->GetCompletedValue() == 0);
    }
    RHI::Shutdown();
    RHI::Shutdown();
    assert(RHI::GetRHI() == nullptr);
    assert(RHI::GetDriver() == RHI::GPUDriver::Unknown);
    assert(RHI::GetCurrentFrame() == 0);
}
