#undef NDEBUG

#include <Graphics.h>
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

    // Draws frames that clear the back buffer to red, until the read-back of one of the size
    // arrives, and checks its pixels. The frames have no window to present to.
    void CheckFrames(u32 width, u32 height)
    {
        Graphics_SetBackBufferExtent(width, height);

        u32 read_width = 0;
        u32 read_height = 0;
        u32 format = 0;
        u64 frame = 0;

        for (u32 index = 0; index < MaxFrames && (read_width != width || read_height != height); ++index)
        {
            assert(BeginFrame());

            RenderGraph& graph = RenderGraph::Get();
            const Vector2i size = GetSwapchain()->GetBackBufferSize();
            const TextureHandle back_buffer = graph.GetBackBuffer();

            RenderPassDesc desc;
            desc.info.name = "Clear";
            desc.color_attachments[0] = { back_buffer, RHI::GPULoadOp::Clear, RHI::GPUStoreOp::Store, RHI::GPUClearValue::Color(1.0f, 0.0f, 0.0f, 1.0f) };
            desc.color_attachment_count = 1;
            desc.width = static_cast<u32>(size.x);
            desc.height = static_cast<u32>(size.y);
            graph.AddRenderPass(desc, [](RenderPassContext&) {});

            Graphics_RequestBackBufferReadback();
            assert(EndFrame());

            if (!Graphics_GetLatestReadbackInfo(&read_width, &read_height, &format, &frame))
            {
                read_width = 0;
                read_height = 0;
            }
        }

        assert(read_width == width && read_height == height);
        assert(format == static_cast<u32>(BackBufferFormat));

        // The back buffer is BGRA, so red is its third byte.
        std::vector<u8> pixels(width * height * 4);
        assert(Graphics_CopyLatestReadback(pixels.data(), width * 4, pixels.size()));

        for (u32 pixel = 0; pixel < width * height; ++pixel)
        {
            assert(pixels[pixel * 4 + 0] == 0);
            assert(pixels[pixel * 4 + 1] == 0);
            assert(pixels[pixel * 4 + 2] == 255);
            assert(pixels[pixel * 4 + 3] == 255);
        }
    }

    void CheckScheduledFrames()
    {
        Graphics_SetBackBufferExtent(16, 8);

        u32 recorded = 0;

        const DelegateHandle handle = OnRecordFrame.Add([&recorded](RenderGraph& graph)
        {
            ++recorded;

            const Viewport viewport = GetViewport();

            RenderPassDesc desc;
            desc.info.name = "Clear";
            desc.color_attachments[0] = { graph.GetBackBuffer(), RHI::GPULoadOp::Clear, RHI::GPUStoreOp::Store, RHI::GPUClearValue::Color(0.0f, 1.0f, 0.0f, 1.0f) };
            desc.color_attachment_count = 1;
            desc.width = static_cast<u32>(viewport.extent.x);
            desc.height = static_cast<u32>(viewport.extent.y);
            graph.AddRenderPass(desc, [](RenderPassContext&) {});
        });

        const u64 first_frame = RHI::GetFrameCounter();

        u32 width = 0;
        u32 height = 0;
        u32 format = 0;
        u64 frame = 0;

        for (u32 index = 0; index < MaxFrames && frame < first_frame; ++index)
        {
            Graphics_RequestBackBufferReadback();
            TickScheduler::Run(0.0f);
            Graphics_GetLatestReadbackInfo(&width, &height, &format, &frame);
        }

        OnRecordFrame.Remove(handle);

        assert(recorded > 0);
        assert(frame >= first_frame && width == 16 && height == 8);

        std::vector<u8> pixels(16 * 8 * 4);
        assert(Graphics_CopyLatestReadback(pixels.data(), 16 * 4, pixels.size()));

        for (u32 pixel = 0; pixel < 16 * 8; ++pixel)
        {
            assert(pixels[pixel * 4 + 0] == 0);
            assert(pixels[pixel * 4 + 1] == 255);
            assert(pixels[pixel * 4 + 2] == 0);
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

        for (u32 index = 0; index < MaxFrames && latest_frame == ~0ull; ++index)
        {
            assert(BeginFrame());

            RenderGraph& graph = RenderGraph::Get();
            const u32 value = static_cast<u32>(GetFrameCounter());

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

            graph.AddCopyPass(desc, [first, second, value](CopyPassContext& context)
            {
                context.FillBuffer(first, 0, 16, value);
                context.FillBuffer(second, 0, 16, ~value);
            });

            assert(readback.Request(graph, first, 4, 8));
            assert(readback.Request(graph, second, 12, 4));
            assert(!readback.Request(graph, second, 0, 4));

            u64 frame = 0;
            const std::span<const u8> bytes = readback.GetLatest(frame);

            if (!bytes.empty())
            {
                latest_frame = frame;
                latest.assign(bytes.begin(), bytes.end());
            }

            assert(EndFrame());
        }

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

        assert(RunBlocking(CreateMesh(key, PrimitiveBuilder().BuildBox()), JobLane::Main));

        const Mesh* mesh = FindMesh(key);
        assert(mesh != nullptr && mesh->IsResident() && mesh->vertices.empty());
        assert(mesh->submeshes.size() == 1 && mesh->submeshes[0].index_count == 36);
        assert(mesh->material_slots.size() == 1 && mesh->material_slots[0].material == 0);
        assert(mesh->allocation.vertices.size >= 24 && mesh->allocation.indices.size >= 36);

        DestroyMesh(key);
        assert(FindMesh(key) == nullptr);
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

    CheckFrames(64, 32);
    CheckFrames(16, 8);
    CheckScheduledFrames();
    CheckBufferReadback();
    CheckRuntimeMesh();

    Module::Unregister(Module::GetModule("GraphicsModule"));
    Module::Unregister(Module::GetModule("RHIModule"));
    Module::Unregister(Module::GetModule("PlatformModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("Headless frames passed\n");
    return 0;
}
