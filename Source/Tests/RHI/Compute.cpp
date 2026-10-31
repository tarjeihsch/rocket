#undef NDEBUG

#include <Common/RHI.h>
#include <Shaders/Bindings.h>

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
        uint32_t buffer_index = 0;
        uint32_t output_index = RHI_BUFFER_COUNT - 1;
        uint32_t texture_index = 0;
        uint32_t sampler_index = RHI_SAMPLER_COUNT - 1;
        uint32_t rw_texture_index = RHI_RW_TEXTURE_COUNT - 1;
        uint32_t parameters_index = 2;
        uint32_t output_offset = 0;
        uint32_t input_offset = 16;
        uint32_t parameter_offset = 16;
        uint32_t mip = 0;
    };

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
        RHI::GPUShaderDesc shader_desc;
        shader_desc.bytecode = bytes.data();
        shader_desc.bytecode_size = bytes.size();
        shader_desc.stage_flag = RHI::GPUShaderStageFlag::Compute;
        std::unique_ptr<RHI::GPUShader> shader(RHI::GetRHI()->CreateShader(shader_desc));
        return std::unique_ptr<RHI::GPUComputePipeline>(RHI::GetRHI()->CreateComputePipeline({ shader.get() }));
    }

    void Run(RHI::GPUDriver driver, const char* write_path, const char* read_path)
    {
        auto* rhi = RHI::GetRHI();
        // Vulkan's existing shared geometry buffers name graphics and transfer
        // families. Keep this test on those queues without changing that backend.
        const auto processing_queue = driver == RHI::GPUDriver::Vulkan ? RHI::GPUQueueFlag::Graphics : RHI::GPUQueueFlag::Compute;
        std::unique_ptr<RHI::GPUCommandList> transfer(rhi->CreateCommandList({ RHI::GPUQueueFlag::Transfer }));
        std::unique_ptr<RHI::GPUCommandList> commands(rhi->CreateCommandList({ processing_queue }));
        std::unique_ptr<RHI::GPUFence> fence(rhi->CreateFence());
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

        auto texture_desc = RHI::GPUTextureDesc::Texture2D(RHI::GPUFormat::RGBA8_UNORM, Width, Height,
            RHI::GPUTextureFlag::SRV | RHI::GPUTextureFlag::SRGBView | RHI::GPUTextureFlag::TransferDst, 2);
        const auto mip0 = rhi->GetTextureCopyFootprint(texture_desc, 0, 0);
        const auto mip1 = rhi->GetTextureCopyFootprint(texture_desc, 1, 0);
        const uint64_t mip0_offset = Align(2048, mip0.offset_alignment);
        const uint64_t mip1_offset = Align(mip0_offset + mip0.size, mip1.offset_alignment);
        const uint64_t zero_offset = Align(mip1_offset + mip1.size, 512);
        assert(zero_offset + BufferSize <= 8192);
        assert(mip0.row_size == Width * 4 && mip0.row_count == Height);
        assert(mip1.row_size == (Width >> 1) * 4 && mip1.row_count == 1);

        std::unique_ptr<RHI::GPUTexture> texture(rhi->CreateTexture(texture_desc));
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
        transfer->Begin();
        for (uint32_t index = 0; index < 4; ++index)
        {
            auto* buffer = index < 3 ? inputs[index].get() : parameters.get();
            transfer->Barrier({ buffer, RHI::GPUAccessType::Undefined, RHI::GPUAccessType::TransferDst });
            transfer->CopyBufferToBuffer(upload.get(), buffer, BufferSize, index * BufferSize, 0);
            handovers[index] = { buffer, RHI::GPUAccessType::TransferDst, RHI::GPUAccessType::ComputeShaderRead,
                RHI::GPUQueueFlag::Transfer, processing_queue };
            transfer->Barrier(handovers[index]);
        }
        transfer->Barrier({ texture.get(), RHI::GPUTextureLayout::Undefined, RHI::GPUTextureLayout::TransferDst });
        transfer->CopyBufferToTexture(upload.get(), mip0_offset, texture.get(), Width, Height, 0, 0);
        transfer->CopyBufferToTexture(upload.get(), mip1_offset, texture.get(), Width >> 1, Height >> 1, 1, 0);
        const RHI::GPUTextureBarrier texture_handover = { texture.get(), RHI::GPUTextureLayout::TransferDst,
            RHI::GPUTextureLayout::ShaderReadOnly, RHI::GPUQueueFlag::Transfer, processing_queue };
        transfer->Barrier(texture_handover);
        transfer->End();
        rhi->Submit(transfer.get(), fence.get(), 1);
        rhi->Wait(processing_queue, fence.get(), 1);

        rhi->SetBuffer(0, inputs[0].get());
        rhi->SetBuffer(2, parameters.get());
        rhi->SetTexture(0, texture.get());
        rhi->SetTexture(2, target.get());
        rhi->SetRWTexture(RHI_RW_TEXTURE_COUNT - 1, target.get(), 0);
        rhi->SetSampler(RHI_SAMPLER_COUNT - 1, sampler.get());

        uint64_t value = 1;
        for (uint32_t phase = 0; phase < 2; ++phase)
        {
            // Reuse live global slots only after the previous phase's fence.
            rhi->SetBuffer(1, inputs[phase + 1].get());
            rhi->SetBuffer(RHI_BUFFER_COUNT - 1, outputs[phase].get());
            auto* output = outputs[phase].get();
            for (uint32_t submission = 0; submission < SubmissionCount; ++submission)
            {
                commands->Begin();
                if (phase == 0 && submission == 0)
                {
                    commands->Barrier(handovers.data(), static_cast<uint32_t>(handovers.size()), &texture_handover, 1);
                }
                commands->Barrier({ output, submission == 0 ? RHI::GPUAccessType::Undefined : RHI::GPUAccessType::TransferSrc,
                    RHI::GPUAccessType::TransferDst });
                commands->CopyBufferToBuffer(upload.get(), output, BufferSize, zero_offset, 0);
                commands->Barrier({ output, RHI::GPUAccessType::TransferDst, RHI::GPUAccessType::ComputeShaderReadWrite });
                commands->Barrier({ target.get(), phase == 0 && submission == 0 ? RHI::GPUTextureLayout::Undefined :
                    RHI::GPUTextureLayout::ShaderReadOnly, RHI::GPUTextureLayout::General });

                PushConstants constants;
                commands->SetComputePipeline(write_pipeline.get());
                commands->SetPushConstants(&constants, sizeof(constants));
                commands->Dispatch(3, 1, 1);
                commands->Barrier({ output, RHI::GPUAccessType::General, RHI::GPUAccessType::General });
                commands->Barrier({ target.get(), RHI::GPUTextureLayout::General, RHI::GPUTextureLayout::General });

                constants.texture_index = 1;
                constants.output_offset = 128;
                constants.parameter_offset = 32;
                constants.mip = 1;
                commands->SetPushConstants(&constants, sizeof(constants));
                commands->Dispatch(3, 1, 1);
                commands->Barrier({ output, RHI::GPUAccessType::ComputeShaderReadWrite, RHI::GPUAccessType::ComputeShaderReadWrite });
                commands->Barrier({ target.get(), RHI::GPUTextureLayout::General, RHI::GPUTextureLayout::ShaderReadOnly });

                constants.texture_index = 2;
                constants.output_offset = 256;
                constants.parameter_offset = 16;
                commands->SetComputePipeline(read_pipeline.get());
                commands->SetPushConstants(&constants, sizeof(constants));
                commands->Dispatch(3, 1, 1);
                commands->Barrier({ output, RHI::GPUAccessType::ComputeShaderReadWrite, RHI::GPUAccessType::TransferSrc });
                commands->CopyBufferToBuffer(output, readback.get(), BufferSize, 0, submission * BufferSize);
                commands->End();
                rhi->Submit(commands.get(), fence.get(), ++value);
                if (driver == RHI::GPUDriver::Vulkan)
                {
                    // The flagship backend's caller retires its current frame
                    // slot before Begin. This headless test keeps frame zero.
                    fence->Wait(value);
                }
            }
            fence->Wait(value);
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
        if (argc != 4)
        {
            throw std::invalid_argument("Expected backend and two shader paths");
        }
        const auto driver = std::string_view(argv[1]) == "Vulkan" ? RHI::GPUDriver::Vulkan : RHI::GPUDriver::Direct3D12;
        RHI::Initialize(driver);
        Run(driver, argv[2], argv[3]);
        RHI::Shutdown();
        RHI::Initialize(driver);
        RHI::Shutdown();
        std::printf("%s bindless compute passed\n", argv[1]);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
