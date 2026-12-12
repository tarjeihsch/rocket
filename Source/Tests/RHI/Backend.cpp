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

    for (const auto driver : { RHI::GPUDriver::Vulkan })
    {
        if (!RHI::IsDriverAvailable(driver))
        {
            continue;
        }
        RHI::Initialize(driver);
        assert(RHI::GetDriver() == driver);
        {
            RHI::IRHI* rhi = RHI::GetRHI();
            RHI::GPUQueue* transfer_queue = rhi->GetQueue(RHI::GPUQueueType::Transfer);
            RHI::GPUQueue* graphics_queue = rhi->GetQueue(RHI::GPUQueueType::Graphics);
            assert(transfer_queue != nullptr && transfer_queue->GetType() == RHI::GPUQueueType::Transfer);
            assert(graphics_queue != nullptr && graphics_queue->GetType() == RHI::GPUQueueType::Graphics);

            std::unique_ptr<RHI::GPUBuffer> source(rhi->CreateBuffer(RHI::GPUBufferDesc::UploadBuffer(256)));
            std::unique_ptr<RHI::GPUBuffer> destination(rhi->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(256)));
            std::unique_ptr<RHI::GPUSemaphore> semaphore(rhi->CreateSemaphore(0));
            std::unique_ptr<RHI::GPUCommandAllocator> transfer_alloc(rhi->CreateCommandAllocator(RHI::GPUQueueType::Transfer));
            std::unique_ptr<RHI::GPUCommandList> commands(rhi->CreateCommandList(transfer_alloc.get()));

            assert(source->GetVirtualAddress() != 0);
            assert(source->GetSize() == 256);
            assert(destination->GetSize() == 256);
            assert(semaphore->GetValue() == 0);
            assert(!semaphore->Wait(1, 0));

            const uint32_t expected = 0x12345678;
            std::memcpy(source->Lock(), &expected, sizeof(expected));
            source->Unlock();

            transfer_alloc->Reset();
            commands->Begin();
            commands->CopyBufferToBuffer(source.get(), destination.get(), sizeof(expected), 0, 0);
            commands->End();

            RHI::GPUCommandList* transfer_list = commands.get();
            const RHI::GPUSemaphoreSubmit signal_one = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(semaphore.get(), 1);
            transfer_queue->Submit(RHI::GPUSubmitInfo::MakeSubmitInfo(&transfer_list, 1, nullptr, 0, &signal_one, 1));
            assert(semaphore->Wait(1));
            assert(semaphore->GetValue() >= 1);

            uint32_t actual = 0;
            std::memcpy(&actual, destination->Lock(), sizeof(actual));
            destination->Unlock();
            assert(actual == expected);

            // Host-side signal + multi-semaphore wait-all and wait-any.
            std::unique_ptr<RHI::GPUSemaphore> host_sem(rhi->CreateSemaphore(5));
            assert(host_sem->GetValue() == 5);
            assert(!host_sem->Wait(10, 0));
            host_sem->Signal(10);
            assert(host_sem->GetValue() == 10);
            assert(host_sem->Wait(10, 0));

            const RHI::GPUSemaphore* sems[2] = { semaphore.get(), host_sem.get() };
            const uint64_t wait_any_values[2] = { 99, 10 };
            assert(rhi->WaitSemaphores(sems, wait_any_values, 2, false, 0));
            assert(!rhi->WaitSemaphores(sems, wait_any_values, 2, true, 0));
            const uint64_t wait_all_values[2] = { 1, 10 };
            assert(rhi->WaitSemaphores(sems, wait_all_values, 2, true, 0));

            // Second transfer waiting on timeline value 1 and signaling value 2.
            transfer_alloc->Reset();
            commands->Begin();
            commands->CopyBufferToBuffer(source.get(), destination.get(), sizeof(expected), 0, 0);
            commands->End();
            const RHI::GPUSemaphoreSubmit wait_one = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(semaphore.get(), 1);
            const RHI::GPUSemaphoreSubmit signal_two = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(semaphore.get(), 2);
            transfer_queue->Submit(RHI::GPUSubmitInfo::MakeSubmitInfo(&transfer_list, 1, &wait_one, 1, &signal_two, 1));
            assert(semaphore->Wait(2));
            std::memcpy(&actual, destination->Lock(), sizeof(actual));
            destination->Unlock();
            assert(actual == expected);

            // Texture round trip with rows narrower than row pitch.
            const auto texture_desc = RHI::GPUTextureDesc::Texture2D(RHI::GPUFormat::RGBA8_UNORM, 5, 3,
                RHI::GPUTextureFlag::TransferSrc | RHI::GPUTextureFlag::TransferDst);
            const auto footprint = rhi->GetTextureCopyFootprint(texture_desc, 0, 0);
            std::unique_ptr<RHI::GPUTexture> texture(rhi->CreateTexture(texture_desc));
            std::unique_ptr<RHI::GPUBuffer> pixels(rhi->CreateBuffer(RHI::GPUBufferDesc::UploadBuffer(footprint.size)));
            std::unique_ptr<RHI::GPUBuffer> readback(rhi->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(footprint.size)));
            std::unique_ptr<RHI::GPUSemaphore> texture_sem(rhi->CreateSemaphore(0));
            std::unique_ptr<RHI::GPUCommandAllocator> gfx_alloc(rhi->CreateCommandAllocator(RHI::GPUQueueType::Graphics));
            std::unique_ptr<RHI::GPUCommandList> graphics(rhi->CreateCommandList(gfx_alloc.get()));

            auto* written = static_cast<uint8_t*>(pixels->Lock());
            for (uint32_t row = 0; row < footprint.row_count; ++row)
            {
                for (uint64_t column = 0; column < footprint.row_size; ++column)
                {
                    written[row * footprint.row_pitch + column] = static_cast<uint8_t>(row * 31 + column);
                }
            }
            pixels->Unlock();

            gfx_alloc->Reset();
            graphics->Begin();
            graphics->Barrier(RHI::GPUTextureBarrier::MakeTextureBarrier(texture.get(), RHI::GPUTextureLayout::Undefined, RHI::GPUTextureLayout::TransferDst));
            graphics->CopyBufferToTexture(pixels.get(), 0, texture.get(), 5, 3, 0, 0);
            graphics->Barrier(RHI::GPUTextureBarrier::MakeTextureBarrier(texture.get(), RHI::GPUTextureLayout::TransferDst, RHI::GPUTextureLayout::TransferSrc));
            graphics->CopyTextureToBuffer(texture.get(), 5, 3, 0, 0, readback.get(), 0);
            graphics->End();

            RHI::GPUCommandList* gfx_list = graphics.get();
            const RHI::GPUSemaphoreSubmit tex_signal = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(texture_sem.get(), 1);
            graphics_queue->Submit(RHI::GPUSubmitInfo::MakeSubmitInfo(&gfx_list, 1, nullptr, 0, &tex_signal, 1));
            assert(texture_sem->Wait(1));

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
        std::unique_ptr<RHI::GPUSemaphore> sem(RHI::GetRHI()->CreateSemaphore(0));
        assert(sem->GetValue() == 0);
    }

    RHI::Shutdown();
    RHI::Shutdown();
    assert(RHI::GetRHI() == nullptr);
    assert(RHI::GetDriver() == RHI::GPUDriver::Unknown);
}
