#undef NDEBUG

#include <GraphicsUtils.h>
#include <Shaders/Bindings.h>

#include <array>
#include <cassert>
#include <cstddef>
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
    constexpr u32 FrameCount = 11;
    constexpr u32 ThreadCount = 16;
    constexpr u32 ResultSize = ThreadCount * 16;
    constexpr u32 FrameCapacity = 1024;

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
            throw std::runtime_error("Could not open user buffer shader");
        }
        const std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        RHI::GPUShaderDesc desc;
        desc.bytecode = bytes.data();
        desc.bytecode_size = bytes.size();
        desc.stage_flag = RHI::GPUShaderStageFlag::Compute;
        std::unique_ptr<RHI::GPUShader> shader(RHI::GetRHI()->CreateShader(desc));
        return std::unique_ptr<RHI::GPUComputePipeline>(RHI::GetRHI()->CreateComputePipeline({ shader.get() }));
    }

    template<typename Exception, typename Function>
    void ExpectFailure(Function function)
    {
        bool rejected = false;
        try
        {
            function();
        }
        catch (const Exception&)
        {
            rejected = true;
        }
        assert(rejected);
    }

    void Run(RHI::GPUDriver driver, const char* path)
    {
        auto* rhi = RHI::GetRHI();
        const auto queue = driver == RHI::GPUDriver::Vulkan ? RHI::GPUQueueFlag::Graphics : RHI::GPUQueueFlag::Compute;
        auto pipeline = CreatePipeline(path);
        std::unique_ptr<RHI::GPUCommandList> copies(rhi->CreateCommandList({ queue }));
        std::unique_ptr<RHI::GPUCommandList> commands(rhi->CreateCommandList({ queue }));
        std::unique_ptr<RHI::GPUFence> fence(rhi->CreateFence());
        std::unique_ptr<RHI::GPUBuffer> external(rhi->CreateBuffer(RHI::GPUBufferDesc::DefaultBuffer(256, RHI::GPUBufferFlag::Storage)));
        std::unique_ptr<RHI::GPUBuffer> staging(rhi->CreateBuffer(RHI::GPUBufferDesc::UploadBuffer(256)));
        std::unique_ptr<RHI::GPUBuffer> output(rhi->CreateBuffer(RHI::GPUBufferDesc::DefaultBuffer(ResultSize, RHI::GPUBufferFlag::Storage)));
        std::unique_ptr<RHI::GPUBuffer> readback(rhi->CreateBuffer(RHI::GPUBufferDesc::ReadbackBuffer(FrameCount * ResultSize)));
        rhi->SetBuffer(1, external.get());
        rhi->SetBuffer(RHI_BUFFER_COUNT - 1, output.get());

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

        UploadBuffer upload;
        upload.Initialize(FrameCapacity, 0);
        UserBufferBuilder builder;
        u32 value = 42;
        ExpectFailure<std::logic_error>([&] { upload.Upload(&value, sizeof(value)); });
        ExpectFailure<std::invalid_argument>([&] { builder.AddBuffer({ external.get(), RHI_BUFFER_COUNT, 0 }); });
        for (u32 entry = 0; entry < MaxUserBufferEntries; ++entry)
        {
            builder.Add(value);
        }
        ExpectFailure<std::invalid_argument>([&] { builder.Add(value); });
        builder.Clear();

        std::array<u64, RHI::CONCURRENT_FRAME_COUNT> retired = {};
        u64 fence_value = 1;
        for (u32 frame = 0; frame < FrameCount; ++frame)
        {
            const u32 slot = RHI::GetCurrentFrame();
            fence->Wait(retired[slot]);
            upload.BeginFrame(slot);
            // Misalign the next allocation to exercise the builder's packing.
            upload.Upload(&value, sizeof(value));
            UserBufferBuilder nested_builder;
            AlignedValue nested_value = { 901 + frame };
            const UserBuffer nested = nested_builder.Add(&nested_value).Build(upload);
            std::array<u32, ThreadCount * 4> values;
            for (u32 index = 0; index < values.size(); ++index)
            {
                values[index] = frame * 1000 + index + 1;
            }
            Parameters parameters = { 17 + frame, 2.0f, frame };
            parameters.nested = nested.references[0];
            builder.Add(parameters).Add(values.data(), static_cast<u32>(values.size()));
            builder.AddBuffer({ external.get(), 1, 16 });
            builder.AddBuffer({ output.get(), RHI_BUFFER_COUNT - 1, 0 });
            const UserBuffer user_buffer = builder.Build(upload);
            assert(user_buffer.references.size() == 4);
            if (driver == RHI::GPUDriver::Vulkan)
            {
                const u64 base = upload.GetBufferSlice().buffer->GetVirtualAddress();
                assert(nested.references[0].address == base + slot * FrameCapacity + 64);
                assert(user_buffer.references[0].address == base + slot * FrameCapacity + 128);
                assert(user_buffer.references[1].address == user_buffer.references[0].address + sizeof(Parameters));
            }
            else
            {
                assert(user_buffer.references[0].descriptor.index == 0);
                assert(nested.references[0].descriptor.offset == slot * FrameCapacity + 64);
                assert(user_buffer.references[0].descriptor.offset == slot * FrameCapacity + 128);
                assert(user_buffer.references[1].descriptor.offset == user_buffer.references[0].descriptor.offset + sizeof(Parameters));
            }
            builder.Clear();

            // A separate allocation with a larger alignment must fit within the
            // current frame even after the packed user-buffer allocation.
            const BufferSlice aligned = upload.Upload(values.data(), 64, 64);
            assert(aligned.offset % 64 == 0);
            ExpectFailure<std::overflow_error>([&] { upload.Upload(values.data(), FrameCapacity); });

            // Record consumers before flushing, as render-graph callbacks do.
            commands->Begin();
            commands->Barrier({ output.get(), frame == 0 ? RHI::GPUAccessType::Undefined : RHI::GPUAccessType::TransferSrc,
                RHI::GPUAccessType::ComputeShaderReadWrite });
            commands->SetComputePipeline(pipeline.get());
            const auto references = user_buffer.GetReferences();
            commands->SetPushConstants(references.data(), static_cast<u32>(references.size_bytes()));
            commands->Dispatch(1, 1, 1);
            commands->Barrier({ output.get(), RHI::GPUAccessType::ComputeShaderReadWrite, RHI::GPUAccessType::TransferSrc });
            commands->CopyBufferToBuffer(output.get(), readback.get(), ResultSize, 0, frame * ResultSize);
            commands->End();

            if (upload.HasPendingCopies())
            {
                copies->Begin();
                upload.Flush(copies.get());
                copies->End();
                rhi->Submit(copies.get(), fence.get(), ++fence_value);
            }
            else
            {
                upload.Flush();
            }
            ExpectFailure<std::logic_error>([&] { upload.Upload(&value, sizeof(value)); });
            rhi->Submit(commands.get(), fence.get(), ++fence_value);
            retired[slot] = fence_value;
            RHI::SetFrameCounter(RHI::GetFrameCounter() + 1);
        }
        fence->Wait(fence_value);
        const auto* results = static_cast<const u32*>(readback->Lock());
        for (u32 frame = 0; frame < FrameCount; ++frame)
        {
            for (u32 thread = 0; thread < ThreadCount; ++thread)
            {
                const u32 first = frame * 1000 + thread * 4 + 1;
                const auto* result = results + frame * ThreadCount * 4 + thread * 4;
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
        if (argc != 3)
        {
            throw std::invalid_argument("Expected backend and shader path");
        }
        const auto driver = std::string_view(argv[1]) == "Vulkan" ? RHI::GPUDriver::Vulkan : RHI::GPUDriver::Direct3D12;
        RHI::Initialize(driver);
        Run(driver, argv[2]);
        RHI::Shutdown();
        std::printf("%s user buffer uploads passed\n", argv[1]);
        return 0;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
