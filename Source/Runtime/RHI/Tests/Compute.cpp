#undef NDEBUG

#include <Common/RHI.h>

#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace
{
    constexpr uint32_t Width = 7;
    constexpr uint32_t Height = 3;
    constexpr uint32_t Count = Width * Height;
    constexpr uint32_t SubmissionCount = 8;
    constexpr uint32_t BufferSize = 512;

    struct PushConstants
    {
        uint64_t inputs[2] = {};
        uint64_t parameters = 0;
        uint64_t output = 0;
        uint32_t texture_index = 0;
        uint32_t sampler_index = RHI::SAMPLER_COUNT - 1;
        uint32_t rw_texture_index = RHI::RW_TEXTURE_COUNT - 1;
        uint32_t output_offset = 0;
        uint32_t input_offset = 16;
        uint32_t parameter_offset = 16;
        uint32_t mip = 0;
        uint32_t padding = 0;
    };

    static_assert(sizeof(PushConstants) == 64);

    uint64_t Align(uint64_t value, uint32_t alignment)
    {
        return (value + alignment - 1) / alignment * alignment;
    }

    std::unique_ptr<RHI::GPUComputePipeline> CreatePipeline(const char* path)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file)
        {
            throw std::runtime_error("Could not open compute shader");
        }
        const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        const RHI::GPUShaderDesc shader_desc = RHI::GPUShaderDesc::MakeShaderDesc(bytes.data(), bytes.size(), RHI::GPUShaderStageFlag::Compute);
        std::unique_ptr<RHI::GPUShader> shader(RHI::GetRHI()->CreateShader(shader_desc));
        return std::unique_ptr<RHI::GPUComputePipeline>(RHI::GetRHI()->CreateComputePipeline(RHI::GPUComputePipelineDesc::MakeComputePipelineDesc(shader.get())));
    }

    void Run(const char* write_path, const char* read_path)
    {
        RHI::IRHI* rhi = RHI::GetRHI();
        const RHI::GPUQueueType processing_queue_type = RHI::GPUQueueType::Graphics;
        RHI::GPUQueue* transfer_queue = rhi->GetQueue(RHI::GPUQueueType::Transfer);
        RHI::GPUQueue* processing_queue = rhi->GetQueue(processing_queue_type);

        std::unique_ptr<RHI::GPUCommandAllocator> transfer_alloc(rhi->CreateCommandAllocator(RHI::GPUQueueType::Transfer));
        std::unique_ptr<RHI::GPUCommandList> transfer(rhi->CreateCommandList(transfer_alloc.get()));
        std::unique_ptr<RHI::GPUCommandAllocator> cmd_alloc(rhi->CreateCommandAllocator(processing_queue_type));
        std::unique_ptr<RHI::GPUCommandList> commands(rhi->CreateCommandList(cmd_alloc.get()));
        std::unique_ptr<RHI::GPUSemaphore> semaphore(rhi->CreateSemaphore(0));
        std::unique_ptr<RHI::GPUBuffer> upload(rhi->CreateBuffer(RHI::GPUBufferDesc::UploadBuffer(8192)));
        std::unique_ptr<RHI::GPUBuffer> readback(rhi->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(BufferSize * SubmissionCount)));

        std::array<std::unique_ptr<RHI::GPUBuffer>, 3> inputs;
        std::array<std::unique_ptr<RHI::GPUBuffer>, 2> outputs;
        const auto storage_desc = RHI::GPUBufferDesc::DefaultBuffer(BufferSize, RHI::GPUBufferFlag::Storage);
        for (auto& buffer : inputs)
        {
            buffer.reset(rhi->CreateBuffer(storage_desc));
        }
        for (auto& buffer : outputs)
        {
            buffer.reset(rhi->CreateBuffer(storage_desc));
        }
        std::unique_ptr<RHI::GPUBuffer> parameters(rhi->CreateBuffer(storage_desc));

        const auto unorm_desc = RHI::GPUTextureDesc::Texture2D(RHI::GPUFormat::RGBA8_UNORM, Width, Height,
            RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::TransferDst, 2);
        const auto srgb_desc = RHI::GPUTextureDesc::Texture2D(RHI::GPUFormat::RGBA8_SRGB, Width, Height,
            RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::TransferDst, 2);
        const auto mip0 = rhi->GetTextureCopyFootprint(unorm_desc, 0, 0);
        const auto mip1 = rhi->GetTextureCopyFootprint(unorm_desc, 1, 0);
        const uint64_t mip0_offset = Align(2048, mip0.offset_alignment);
        const uint64_t mip1_offset = Align(mip0_offset + mip0.size, mip1.offset_alignment);
        const uint64_t zero_offset = Align(mip1_offset + mip1.size, 512);
        assert(zero_offset + BufferSize <= 8192);
        assert(mip0.row_size == Width * 4 && mip0.row_count == Height);
        assert(mip1.row_size == (Width >> 1) * 4 && mip1.row_count == 1);

        std::unique_ptr<RHI::GPUTexture> texture_unorm(rhi->CreateTexture(unorm_desc));
        std::unique_ptr<RHI::GPUTexture> texture_srgb(rhi->CreateTexture(srgb_desc));
        const auto target_desc = RHI::GPUTextureDesc::Texture2D(RHI::GPUFormat::R32_UINT, Width, Height,
            RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::UAV);
        std::unique_ptr<RHI::GPUTexture> target(rhi->CreateTexture(target_desc));
        auto sampler_desc = RHI::GPUSamplerDesc::PointClamp();
        sampler_desc.maxLod = 1;
        std::unique_ptr<RHI::GPUSampler> sampler(rhi->CreateSampler(sampler_desc));
        auto write_pipeline = CreatePipeline(write_path);
        auto read_pipeline = CreatePipeline(read_path);

        auto* bytes = static_cast<uint8_t*>(upload->Lock());
        std::memset(bytes, 0, 8192);
        for (uint32_t index = 0; index < Count; ++index)
        {
            const uint32_t values[] = { index * 3 + 5, index * 7 + 11, index * 7 + 1011 };
            for (uint32_t buffer = 0; buffer < 3; ++buffer)
            {
                std::memcpy(bytes + buffer * BufferSize + 16 + index * 4, &values[buffer], 4);
            }
        }
        const uint32_t first_data[] = { 100, 0x4000, Width, Height };
        const uint32_t second_data[] = { 200, 0x4000, Width, Height };
        std::memcpy(bytes + 1536 + 16, first_data, sizeof(first_data));
        std::memcpy(bytes + 1536 + 32, second_data, sizeof(second_data));
        for (uint32_t row = 0; row < mip0.row_count; ++row)
        {
            std::memset(bytes + mip0_offset + row * mip0.row_pitch, 64, static_cast<size_t>(mip0.row_size));
        }
        std::memset(bytes + mip1_offset, 128, static_cast<size_t>(mip1.row_size));
        upload->Unlock();

        std::array<RHI::GPUBufferBarrier, 4> handovers;
        std::array<RHI::GPUTextureBarrier, 2> texture_handovers;
        transfer_alloc->Reset();
        transfer->Begin();
        for (uint32_t index = 0; index < 4; ++index)
        {
            auto* buffer = index < 3 ? inputs[index].get() : parameters.get();
            transfer->Barrier(RHI::GPUBufferBarrier::MakeBufferBarrier(buffer, RHI::GPUAccessType::Undefined, RHI::GPUAccessType::TransferDst));
            transfer->CopyBufferToBuffer(upload.get(), buffer, BufferSize, index * BufferSize, 0);
            handovers[index] = RHI::GPUBufferBarrier::MakeBufferBarrier(buffer, RHI::GPUAccessType::TransferDst, RHI::GPUAccessType::ComputeShaderRead,
                RHI::GPUQueueType::Transfer, processing_queue_type);
            transfer->Barrier(handovers[index]);
        }

        RHI::GPUTexture* src_textures[2] = { texture_unorm.get(), texture_srgb.get() };
        for (uint32_t t = 0; t < 2; ++t)
        {
            transfer->Barrier(RHI::GPUTextureBarrier::MakeTextureBarrier(src_textures[t], RHI::GPUTextureLayout::Undefined, RHI::GPUTextureLayout::TransferDst));
            transfer->CopyBufferToTexture(upload.get(), mip0_offset, src_textures[t], Width, Height, 0, 0);
            transfer->CopyBufferToTexture(upload.get(), mip1_offset, src_textures[t], Width >> 1, Height >> 1, 1, 0);
            texture_handovers[t] = RHI::GPUTextureBarrier::MakeTextureBarrier(src_textures[t], RHI::GPUTextureLayout::TransferDst,
                RHI::GPUTextureLayout::ShaderReadOnly, RHI::GPUQueueType::Transfer, processing_queue_type);
            transfer->Barrier(texture_handovers[t]);
        }
        transfer->End();

        RHI::GPUCommandList* transfer_list = transfer.get();
        const RHI::GPUSemaphoreSubmit transfer_signal = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(semaphore.get(), 1);
        transfer_queue->Submit(RHI::GPUSubmitInfo::MakeSubmitInfo(&transfer_list, 1, nullptr, 0, &transfer_signal, 1));

        rhi->SetTexture(0, texture_unorm.get());
        rhi->SetTexture(1, texture_srgb.get());
        rhi->SetTexture(2, target.get());
        rhi->SetRWTexture(RHI::RW_TEXTURE_COUNT - 1, target.get(), 0);
        rhi->SetSampler(RHI::SAMPLER_COUNT - 1, sampler.get());

        uint64_t value = 1;
        for (uint32_t phase = 0; phase < 2; ++phase)
        {
            auto* output = outputs[phase].get();
            for (uint32_t submission = 0; submission < SubmissionCount; ++submission)
            {
                cmd_alloc->Reset();
                commands->Begin();
                if (phase == 0 && submission == 0)
                {
                    commands->Barrier(handovers.data(), static_cast<uint32_t>(handovers.size()),
                        texture_handovers.data(), static_cast<uint32_t>(texture_handovers.size()));
                }
                commands->Barrier(RHI::GPUBufferBarrier::MakeBufferBarrier(output,
                    submission == 0 ? RHI::GPUAccessType::Undefined : RHI::GPUAccessType::TransferSrc,
                    RHI::GPUAccessType::TransferDst));
                commands->CopyBufferToBuffer(upload.get(), output, BufferSize, zero_offset, 0);
                commands->Barrier(RHI::GPUBufferBarrier::MakeBufferBarrier(output, RHI::GPUAccessType::TransferDst, RHI::GPUAccessType::ComputeShaderReadWrite));
                commands->Barrier(RHI::GPUTextureBarrier::MakeTextureBarrier(target.get(),
                    phase == 0 && submission == 0 ? RHI::GPUTextureLayout::Undefined : RHI::GPUTextureLayout::ShaderReadOnly,
                    RHI::GPUTextureLayout::General));

                PushConstants constants;
                constants.inputs[0] = inputs[0]->GetVirtualAddress();
                constants.inputs[1] = inputs[phase + 1]->GetVirtualAddress();
                constants.parameters = parameters->GetVirtualAddress();
                constants.output = output->GetVirtualAddress();
                commands->SetComputePipeline(write_pipeline.get());
                commands->SetPushConstants(&constants, sizeof(constants));
                commands->Dispatch(3, 1, 1);
                commands->Barrier(RHI::GPUBufferBarrier::MakeBufferBarrier(output, RHI::GPUAccessType::General, RHI::GPUAccessType::General));
                commands->Barrier(RHI::GPUTextureBarrier::MakeTextureBarrier(target.get(), RHI::GPUTextureLayout::General, RHI::GPUTextureLayout::General));

                constants.texture_index = 1;
                constants.output_offset = 128;
                constants.parameter_offset = 32;
                constants.mip = 1;
                commands->SetPushConstants(&constants, sizeof(constants));
                commands->Dispatch(3, 1, 1);
                commands->Barrier(RHI::GPUBufferBarrier::MakeBufferBarrier(output, RHI::GPUAccessType::ComputeShaderReadWrite, RHI::GPUAccessType::ComputeShaderReadWrite));
                commands->Barrier(RHI::GPUTextureBarrier::MakeTextureBarrier(target.get(), RHI::GPUTextureLayout::General, RHI::GPUTextureLayout::ShaderReadOnly));

                constants.texture_index = 2;
                constants.output_offset = 256;
                constants.parameter_offset = 16;
                commands->SetComputePipeline(read_pipeline.get());
                commands->SetPushConstants(&constants, sizeof(constants));
                commands->Dispatch(3, 1, 1);
                commands->Barrier(RHI::GPUBufferBarrier::MakeBufferBarrier(output, RHI::GPUAccessType::ComputeShaderReadWrite, RHI::GPUAccessType::TransferSrc));
                commands->CopyBufferToBuffer(output, readback.get(), BufferSize, 0, submission * BufferSize);
                commands->End();

                RHI::GPUCommandList* cmd_list = commands.get();
                const RHI::GPUSemaphoreSubmit wait_transfer = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(semaphore.get(), 1);
                const RHI::GPUSemaphoreSubmit signal_next = RHI::GPUSemaphoreSubmit::MakeSemaphoreSubmit(semaphore.get(), ++value);
                const bool need_transfer_wait = (phase == 0 && submission == 0);
                processing_queue->Submit(RHI::GPUSubmitInfo::MakeSubmitInfo(
                    &cmd_list, 1,
                    need_transfer_wait ? &wait_transfer : nullptr, need_transfer_wait ? 1u : 0u,
                    &signal_next, 1));
                assert(semaphore->Wait(value));
            }

            const auto* results = static_cast<const uint32_t*>(readback->Lock());
            for (uint32_t submission = 0; submission < SubmissionCount; ++submission)
            {
                const auto* result = results + submission * BufferSize / 4;
                for (uint32_t index = 0; index < Count; ++index)
                {
                    const uint32_t input = index & 1 ? index * 7 + 11 + phase * 1000 : index * 3 + 5;
                    assert(result[index] == input + 100 + 64);
                    assert(result[32 + index] == input + 200 + 55);
                    assert(result[64 + index] == input + 200 + 55 + 0x4000 + 100);
                }
                assert(result[96] == Count * 3);
            }
            readback->Unlock();
        }

        rhi->WaitIdle();
    }
}

int main(int argc, char** argv)
{
    try
    {
        if (argc != 3)
        {
            throw std::invalid_argument("Expected two shader paths");
        }
        RHI::Initialize(RHI::GPUDriver::Vulkan);
        Run(argv[1], argv[2]);
        RHI::Shutdown();
        RHI::Initialize(RHI::GPUDriver::Vulkan);
        RHI::Shutdown();
        std::printf("Vulkan bindless compute passed\n");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
