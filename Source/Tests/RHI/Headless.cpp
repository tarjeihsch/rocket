#undef NDEBUG

#include <Graphics.h>
#include <GraphicsGlobals.h>
#include <GraphicsUtils.h>
#include <Hash.h>
#include <Jobs/Task.h>
#include <Module.h>
#include <TickScheduler.h>

#include <cassert>
#include <cstdio>
#include <cstring>
#include <span>
#include <vector>

namespace
{
    // How many frames a read-back may take to arrive, which is CONCURRENT_FRAME_COUNT,
    // with room for a swapchain made again at another size.
    constexpr u32 MaxFrames = 16;

    struct ClearColor
    {
        u8 r, g, b, a;
    };

    // Draws frames that clear the back buffer to the color, until the read-back of one of the size
    // recorded after the call arrives, and checks its pixels. The frames have no window to present to.
    void CheckFrames(u32 width, u32 height, ClearColor color)
    {
        Graphics_SetBackBufferExtent(width, height);

        u32 recorded = 0;

        const DelegateHandle handle = OnRecordFrame.Add([&recorded, color](Frame& frame)
        {
            ++recorded;

            RenderPassDesc desc;
            desc.info.name = "Clear";
            desc.color_attachments[0] = { frame.back_buffer, RHI::GPULoadOp::Clear, RHI::GPUStoreOp::Store,
                RHI::GPUClearValue::Color(color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f) };
            desc.color_attachment_count = 1;
            desc.width = static_cast<u32>(frame.extent.x);
            desc.height = static_cast<u32>(frame.extent.y);
            frame.graph.AddRenderPass(desc, [](PassContext&)
            {
            });
        });

        const u64 first_frame = RHI::GetFrameCounter() + 1;

        u32 read_width = 0;
        u32 read_height = 0;
        u32 format = 0;
        u64 frame = 0;

        for (u32 index = 0; index < MaxFrames && (frame < first_frame || read_width != width || read_height != height); ++index)
        {
            Graphics_RequestBackBufferReadback();
            TickScheduler::Run(0.0f);

            if (!Graphics_GetLatestReadbackInfo(&read_width, &read_height, &format, &frame))
            {
                frame = 0;
            }
        }

        OnRecordFrame.Remove(handle);

        assert(recorded > 0);
        assert(frame >= first_frame && read_width == width && read_height == height);
        assert(format == static_cast<u32>(BackBufferFormat));

        // The back buffer is BGRA.
        std::vector<u8> pixels(width * height * 4);
        assert(Graphics_CopyLatestReadback(pixels.data(), width * 4, pixels.size()));

        for (u32 pixel = 0; pixel < width * height; ++pixel)
        {
            assert(pixels[pixel * 4 + 0] == color.b);
            assert(pixels[pixel * 4 + 1] == color.g);
            assert(pixels[pixel * 4 + 2] == color.r);
            assert(pixels[pixel * 4 + 3] == color.a);
        }
    }

    // Fills two buffers with values of the frame and reads parts of both back, which arrive in the
    // order they were requested, CONCURRENT_FRAME_COUNT frames later.
    void CheckBufferReadback()
    {
        BufferReadback readback;
        readback.Initialize(12, "HeadlessReadback");

        u64 latest_frame = ~0ull;
        std::vector<u8> latest;

        const DelegateHandle handle = OnRecordFrame.Add([&](Frame& frame)
        {
            RenderGraph& graph = frame.graph;
            const u32 value = static_cast<u32>(frame.number);

            const BufferHandle first = graph.CreateBuffer("ReadbackFirst", RHI::GPUBufferDesc::DefaultBuffer(16, RHI::GPUBufferFlag::Storage));
            const BufferHandle second = graph.CreateBuffer("ReadbackSecond", RHI::GPUBufferDesc::DefaultBuffer(16, RHI::GPUBufferFlag::Storage));

            const BufferUse uses[] =
            {
                { first, RHI::GPUAccessType::TransferDst, ResourceUsage::Write },
                { second, RHI::GPUAccessType::TransferDst, ResourceUsage::Write }
            };

            PassDesc desc;
            desc.info = { "FillReadbackSources" };
            desc.buffers = uses;

            graph.AddCopyPass(desc, [first, second, value](PassContext& context)
            {
                context.FillBuffer(first, 0, 16, value);
                context.FillBuffer(second, 0, 16, ~value);
            });

            assert(readback.Request(graph, first, 4, 8));
            assert(readback.Request(graph, second, 12, 4));
            assert(!readback.Request(graph, second, 0, 4));

            u64 latest_number = 0;
            const std::span<const u8> bytes = readback.GetLatest(latest_number);

            if (!bytes.empty())
            {
                latest_frame = latest_number;
                latest.assign(bytes.begin(), bytes.end());
            }
        });

        for (u32 index = 0; index < MaxFrames && latest_frame == ~0ull; ++index)
        {
            TickScheduler::Run(0.0f);
        }

        OnRecordFrame.Remove(handle);

        assert(latest_frame != ~0ull && latest.size() == 12);

        u32 words[3] = {};
        std::memcpy(words, latest.data(), sizeof(words));

        const u32 value = static_cast<u32>(latest_frame);
        assert(words[0] == value && words[1] == value && words[2] == ~value);

        readback.Reset();
    }

    void CheckRuntimeMesh()
    {
        constexpr u64 key = HashName("HeadlessBox");

        assert(RunBlocking(Graphics::CreateMesh(key, PrimitiveBuilder().BuildBox()), JobLane::Main));

        const Mesh* mesh = Graphics::FindMesh(key);
        assert(mesh != nullptr && mesh->IsResident() && mesh->vertices.empty());
        assert(mesh->submeshes.size() == 1 && mesh->submeshes[0].index_count == 36);
        assert(mesh->material_slots.size() == 1 && mesh->material_slots[0].material == 0);
        assert(mesh->allocation.vertices.size >= 24 && mesh->allocation.indices.size >= 36);

        Graphics::DestroyMesh(key);
        assert(Graphics::FindMesh(key) == nullptr);
    }
}

// Starts the modules the editor starts, without a window, so Graphics renders into back
// buffers of its own, and reads two sizes of them back.
int main()
{
    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("PlatformModule"));
    Module::Register(Module::GetModule("RHIModule"));

    // Set before the module starts, as the editor does, which sizes the first swapchain.
    Graphics_SetBackBufferExtent(64, 32);
    Module::Register(Module::GetModule("GraphicsModule"));

    CheckFrames(64, 32, { 255, 0, 0, 255 });
    CheckFrames(16, 8, { 0, 255, 0, 255 });
    CheckBufferReadback();
    CheckRuntimeMesh();

    Module::Unregister(Module::GetModule("GraphicsModule"));
    Module::Unregister(Module::GetModule("RHIModule"));
    Module::Unregister(Module::GetModule("PlatformModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("Headless frames passed\n");
    return 0;
}
