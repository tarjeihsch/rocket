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

            // A texture round trip, with rows narrower than the D3D12 row pitch.
            const auto texture_desc = RHI::GPUTextureDesc::Texture2D(RHI::GPUFormat::RGBA8_UNORM, 5, 3,
                RHI::GPUTextureFlag::TransferSrc | RHI::GPUTextureFlag::TransferDst);
            const auto footprint = rhi->GetTextureCopyFootprint(texture_desc, 0, 0);
            std::unique_ptr<RHI::GPUTexture> texture(rhi->CreateTexture(texture_desc));
            std::unique_ptr<RHI::GPUBuffer> pixels(rhi->CreateBuffer(RHI::GPUBufferDesc::UploadBuffer(footprint.size)));
            std::unique_ptr<RHI::GPUBuffer> readback(rhi->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(footprint.size)));
            std::unique_ptr<RHI::GPUFence> texture_fence(rhi->CreateFence());
            std::unique_ptr<RHI::GPUCommandList> graphics(rhi->CreateCommandList({ RHI::GPUQueueFlag::Graphics }));
            auto* written = static_cast<uint8_t*>(pixels->Lock());
            for (uint32_t row = 0; row < footprint.row_count; ++row)
            {
                for (uint64_t column = 0; column < footprint.row_size; ++column)
                {
                    written[row * footprint.row_pitch + column] = static_cast<uint8_t>(row * 31 + column);
                }
            }
            pixels->Unlock();
            graphics->Begin();
            graphics->Barrier(RHI::GPUTextureBarrier{ texture.get(), RHI::GPUTextureLayout::Undefined, RHI::GPUTextureLayout::TransferDst });
            graphics->CopyBufferToTexture(pixels.get(), 0, texture.get(), 5, 3, 0, 0);
            graphics->Barrier(RHI::GPUTextureBarrier{ texture.get(), RHI::GPUTextureLayout::TransferDst, RHI::GPUTextureLayout::TransferSrc });
            graphics->CopyTextureToBuffer(texture.get(), 5, 3, 0, 0, readback.get(), 0);
            graphics->End();
            rhi->Submit(graphics.get(), texture_fence.get(), 1);
            texture_fence->Wait(1);
            const auto* read = static_cast<const uint8_t*>(readback->Lock());
            for (uint32_t row = 0; row < footprint.row_count; ++row)
            {
                for (uint64_t column = 0; column < footprint.row_size; ++column)
                {
                    assert(read[row * footprint.row_pitch + column] == static_cast<uint8_t>(row * 31 + column));
                }
            }
            readback->Unlock();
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
