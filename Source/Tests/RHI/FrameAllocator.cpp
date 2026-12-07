#undef NDEBUG

#include <GraphicsUtils.h>

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <vector>

namespace
{
    constexpr u32 FrameCount = 11;
    constexpr u32 ThreadCount = 16;
    constexpr u32 ResultSize = ThreadCount * 16;
    constexpr u64 FrameCapacity = 1024;

    struct alignas(16) Parameters
    {
        u32 bias;
        float scale;
        u32 frame;
        u32 reserved = 0;
        ShaderBufferReference nested;
        u32 padding[2] = {};
    };

    static_assert(sizeof(Parameters) == 32 && offsetof(Parameters, nested) == 16);

    struct alignas(64) AlignedValue
    {
        u32 value;
    };

    std::unique_ptr<RHI::GPUComputePipeline> CreatePipeline(const char* path)
    {
        std::ifstream file(path, std::ios::binary);

        if (!file)
        {
            throw std::runtime_error("Could not open the frame allocator shader");
        }

        const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

        RHI::GPUShaderDesc desc;
        desc.bytecode = bytes.data();
        desc.bytecode_size = bytes.size();
        desc.stage_flag = RHI::GPUShaderStageFlag::Compute;

        std::unique_ptr<RHI::GPUShader> shader(RHI::GetRHI()->CreateShader(desc));
        return std::unique_ptr<RHI::GPUComputePipeline>(RHI::GetRHI()->CreateComputePipeline({ shader.get() }));
    }

    void Run(const char* path)
    {
        RHI::IRHI* rhi = RHI::GetRHI();
        std::unique_ptr<RHI::GPUComputePipeline> pipeline = CreatePipeline(path);
        std::unique_ptr<RHI::GPUCommandList> copies(rhi->CreateCommandList({ RHI::GPUQueueFlag::Graphics }));
        std::unique_ptr<RHI::GPUCommandList> commands(rhi->CreateCommandList({ RHI::GPUQueueFlag::Graphics }));
        std::unique_ptr<RHI::GPUFence> fence(rhi->CreateFence());
        std::unique_ptr<RHI::GPUBuffer> external(rhi->CreateBuffer(RHI::GPUBufferDesc::DefaultBuffer(256, RHI::GPUBufferFlag::Storage)));
        std::unique_ptr<RHI::GPUBuffer> staging(rhi->CreateBuffer(RHI::GPUBufferDesc::UploadBuffer(256)));
        std::unique_ptr<RHI::GPUBuffer> output(rhi->CreateBuffer(RHI::GPUBufferDesc::DefaultBuffer(ResultSize, RHI::GPUBufferFlag::Storage)));
        std::unique_ptr<RHI::GPUBuffer> readback(rhi->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(FrameCount * ResultSize)));

        std::array<u32, 64> external_data;

        for (u32 index = 0; index < external_data.size(); ++index)
        {
            external_data[index] = 101 + index * 7;
        }

        std::memcpy(staging->Lock(), external_data.data(), sizeof(external_data));
        staging->Unlock();

        copies->Begin();
        copies->Barrier({ external.get(), RHI::GPUAccessType::Undefined, RHI::GPUAccessType::TransferDst });
        copies->CopyBufferToBuffer(staging.get(), external.get(), sizeof(external_data), 0, 0);
        copies->Barrier({ external.get(), RHI::GPUAccessType::TransferDst, RHI::GPUAccessType::General });
        copies->End();
        rhi->Submit(copies.get(), fence.get(), 1);
        fence->Wait(1);

        FrameAllocator upload;
        upload.Initialize(FrameCapacity);

        const u64 base = upload.GetBuffer()->GetVirtualAddress();
        const ShaderBufferReference external_reference = { external->GetVirtualAddress() + 16 };
        const ShaderBufferReference output_reference = { output->GetVirtualAddress() };

        std::array<u64, RHI::CONCURRENT_FRAME_COUNT> retired = {};
        u64 fence_value = 1;
        u32 value = 42;

        for (u32 frame = 0; frame < FrameCount; ++frame)
        {
            const u32 slot = RHI::GetCurrentFrame();
            const u64 slice = base + slot * FrameCapacity;

            fence->Wait(retired[slot]);
            upload.BeginFrame(slot);

            // Misaligns what follows, which each upload aligns again.
            assert(upload.Upload(value).address == slice);

            const ShaderBufferReference nested = upload.Upload(AlignedValue{ 901 + frame });
            assert(nested.address == slice + 64);

            std::array<u32, ThreadCount * 4> values;

            for (u32 index = 0; index < values.size(); ++index)
            {
                values[index] = frame * 1000 + index + 1;
            }

            Parameters parameters = { 17 + frame, 2.0f, frame };
            parameters.nested = nested;

            const ShaderBufferReference parameters_reference = upload.Upload(parameters);
            const ShaderBufferReference values_reference = upload.Upload(std::span<const u32>(values));
            assert(parameters_reference.address == slice + 128);
            assert(values_reference.address == parameters_reference.address + sizeof(Parameters));

            const FrameAllocator::Allocation aligned = upload.Allocate(64, 64);
            assert(aligned.data != nullptr && aligned.offset % 64 == 0 && aligned.reference.address == base + aligned.offset);

            // A slice that is full gives nothing, and the allocations before it stay.
            assert(upload.Allocate(FrameCapacity).data == nullptr);

            const PushData push = { parameters_reference, values_reference, external_reference, output_reference };
            const std::span<const ShaderBufferReference> references = push.Get();

            commands->Begin();
            commands->Barrier({ output.get(), frame == 0 ? RHI::GPUAccessType::Undefined : RHI::GPUAccessType::TransferSrc, RHI::GPUAccessType::ComputeShaderReadWrite });
            commands->SetComputePipeline(pipeline.get());
            commands->SetPushConstants(references.data(), static_cast<u32>(references.size_bytes()));
            commands->Dispatch(1, 1, 1);
            commands->Barrier({ output.get(), RHI::GPUAccessType::ComputeShaderReadWrite, RHI::GPUAccessType::TransferSrc });
            commands->CopyBufferToBuffer(output.get(), readback.get(), ResultSize, 0, frame * ResultSize);
            commands->End();

            rhi->Submit(commands.get(), fence.get(), ++fence_value);
            retired[slot] = fence_value;
            RHI::SetFrameCounter(RHI::GetFrameCounter() + 1);
        }

        fence->Wait(fence_value);

        const u32* results = static_cast<const u32*>(readback->Lock());

        for (u32 frame = 0; frame < FrameCount; ++frame)
        {
            for (u32 thread = 0; thread < ThreadCount; ++thread)
            {
                const u32 first = frame * 1000 + thread * 4 + 1;
                const u32* result = results + frame * ThreadCount * 4 + thread * 4;

                assert(result[0] == first + 17 + frame);
                assert(result[1] == (first + 1) * 2);
                assert(result[2] == external_data[4 + thread] + 901 + frame);
                assert(result[3] == first * 2 + 5 + frame);
            }
        }

        readback->Unlock();
        rhi->WaitIdle();
    }
}

int main(int argc, char** argv)
{
    try
    {
        if (argc != 2)
        {
            throw std::invalid_argument("Expected the shader path");
        }

        RHI::Initialize(RHI::GPUDriver::Vulkan);
        Run(argv[1]);
        RHI::Shutdown();

        std::printf("Frame allocator uploads passed\n");
        return 0;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
