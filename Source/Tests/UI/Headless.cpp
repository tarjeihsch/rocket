#undef NDEBUG

#include <cassert>
#include <cstdio>
#include <vector>

#include <Asset.h>
#include <Graphics.h>
#include <GraphicsGlobals.h>
#include <GraphicsUtils.h>
#include <Module.h>
#include <TickScheduler.h>
#include <UI.h>
#include <UIGlobals.h>

namespace
{
    constexpr u32 Width = 128;
    constexpr u32 Height = 128;

    // Room for the shaders and the font to load and a read-back to come back.
    constexpr u32 MaxFrames = 600;

    struct Pixel
    {
        u8 r = 0;
        u8 g = 0;
        u8 b = 0;
    };

    struct Image
    {
        std::vector<Pixel> pixels;

        Pixel At(u32 x, u32 y) const
        {
            return pixels[static_cast<size_t>(y) * Width + x];
        }
    };

    // An opaque fill, its sRGB encoding on the back buffer, and an empty one.
    constexpr float Half = 0.5f;
    constexpr u8 HalfEncoded = 188;
    const Vector4 Transparent(0.0f, 0.0f, 0.0f, 0.0f);

    bool IsBlack(Pixel pixel)
    {
        return pixel.r == 0 && pixel.g == 0 && pixel.b == 0;
    }

    bool IsNear(u8 value, u8 expected)
    {
        return value + 2 >= expected && value <= expected + 2;
    }

    UILayout MakeRootLayout(float x, float y, UISize width, UISize height)
    {
        UILayout layout;
        layout.position = UIPosition::Absolute;
        layout.width = width;
        layout.height = height;
        layout.offset = Vector2(x, y);
        return layout;
    }

    // A red panel, a clipping panel with a green child twice its size, and a line of text.
    void DeclareUI(float)
    {
        g_ui_theme.window_color = Vector4(Half, 0.0f, 0.0f, 1.0f);
        UI::BeginPanel("Fill", MakeRootLayout(8.0f, 8.0f, { UISizing::Fixed, 40.0f }, { UISizing::Fixed, 40.0f }));
        UI::EndPanel();

        UILayout clip = MakeRootLayout(64.0f, 8.0f, { UISizing::Fixed, 24.0f }, { UISizing::Fixed, 24.0f });
        clip.overflow = UIOverflow::Clip;

        g_ui_theme.window_color = Transparent;
        UI::BeginPanel("Clip", clip);

        UILayout child;
        child.width = { UISizing::Fixed, 48.0f };
        child.height = { UISizing::Fixed, 48.0f };

        g_ui_theme.window_color = Vector4(0.0f, Half, 0.0f, 1.0f);
        UI::BeginPanel("Child", child);
        UI::EndPanel();
        UI::EndPanel();

        g_ui_theme.window_color = Transparent;
        UI::BeginPanel("Text", MakeRootLayout(8.0f, 72.0f, { UISizing::Fixed, 112.0f }, { UISizing::Fixed, 48.0f }));
        UI::Text("WWWW");
        UI::EndPanel();
    }

    // Clears the back buffer before the UI draws over it.
    void ClearBackBuffer(Frame& frame)
    {
        RenderGraph& graph = frame.graph;

        RenderPassDesc desc;
        desc.info = { "Clear", false };
        desc.color_attachments[0] = { frame.back_buffer, RHI::GPULoadOp::Clear, RHI::GPUStoreOp::Store, RHI::GPUClearValue::Color(0.0f, 0.0f, 0.0f, 1.0f) };
        desc.color_attachment_count = 1;
        desc.width = Width;
        desc.height = Height;

        graph.AddRenderPass(desc, [](PassContext&)
        {
        });
    }

    // Runs frames until a read-back of the back buffer requested from now on arrives.
    Image ReadBack()
    {
        const u64 first_frame = RHI::GetFrameCounter();

        for (u32 index = 0; index < MaxFrames; ++index)
        {
            Graphics_RequestBackBufferReadback();
            TickScheduler::Run(0.0f);

            u32 width = 0;
            u32 height = 0;
            u32 format = 0;
            u64 frame = 0;

            if (Graphics_GetLatestReadbackInfo(&width, &height, &format, &frame) && frame >= first_frame)
            {
                assert(width == Width && height == Height && format == static_cast<u32>(BackBufferFormat));

                std::vector<u8> pixels(static_cast<size_t>(Width) * Height * 4);
                assert(Graphics_CopyLatestReadback(pixels.data(), Width * 4, pixels.size()));

                Image image;
                image.pixels.resize(static_cast<size_t>(Width) * Height);

                for (size_t pixel = 0; pixel < image.pixels.size(); ++pixel)
                {
                    const u8* bgra = pixels.data() + pixel * 4;
                    image.pixels[pixel] = { bgra[2], bgra[1], bgra[0] };
                }

                return image;
            }
        }

        assert(false && "The read-back never arrived");
        return {};
    }

    // Frames until the UI has drawn the fill, which waits for its shaders to load.
    Image ReadDrawnUI()
    {
        for (u32 attempt = 0; attempt < MaxFrames; ++attempt)
        {
            const Image image = ReadBack();

            if (!IsBlack(image.At(28, 28)))
            {
                return image;
            }
        }

        assert(false && "The UI never drew");
        return {};
    }

    bool HasText(const Image& image)
    {
        for (u32 y = 72; y < 120; ++y)
        {
            for (u32 x = 8; x < 120; ++x)
            {
                if (!IsBlack(image.At(x, y)))
                {
                    return true;
                }
            }
        }

        return false;
    }
}

// Starts the modules a game starts, without a window, and reads back what the UI draws over a
// back buffer an earlier listener clears, with the shaders and fonts cooked beside the test.
int main()
{
    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("PlatformModule"));
    Module::Register(Module::GetModule("RHIModule"));

    Graphics_SetBackBufferExtent(Width, Height);
    Module::Register(Module::GetModule("GraphicsModule"));
    Module::Register(Module::GetModule("AssetModule"));
    AssetManager::Get().MountCooked(false);

    const DelegateHandle clear = OnRecordFrame.Add(ClearBackBuffer);
    Module::Register(Module::GetModule("UIModule"));

    const u64 font = AssetManager::Get().FindId("Rocket/Fonts/Roboto-Regular.font");
    assert(font != 0);
    AssetManager::Get().Pin(font);
    assert(AssetManager::Get().LoadNow(font));
    g_ui_theme.font = font;

    TickScheduler::Register(TickScheduler::Stage::Simulation, 0, "UIHeadlessDeclare", DeclareUI);

    Image image = ReadDrawnUI();

    // The fill, and black outside every panel.
    const Pixel fill = image.At(28, 28);
    assert(IsNear(fill.r, HalfEncoded) && fill.g == 0 && fill.b == 0);
    assert(IsBlack(image.At(4, 4)) && IsBlack(image.At(56, 28)) && IsBlack(image.At(124, 124)));

    // The child inside its parent, and black where the parent's scissor cuts it.
    const Pixel child = image.At(76, 20);
    assert(child.r == 0 && IsNear(child.g, HalfEncoded) && child.b == 0);
    assert(IsBlack(image.At(100, 20)) && IsBlack(image.At(76, 44)));

    // The text draws once its font atlas is on the GPU.
    for (u32 attempt = 0; attempt < MaxFrames && !HasText(image); ++attempt)
    {
        image = ReadBack();
    }

    assert(HasText(image));

    TickScheduler::Unregister("UIHeadlessDeclare");
    AssetManager::Get().Unpin(font);

    Module::Unregister(Module::GetModule("UIModule"));
    OnRecordFrame.Remove(clear);

    Module::Unregister(Module::GetModule("AssetModule"));
    Module::Unregister(Module::GetModule("GraphicsModule"));
    Module::Unregister(Module::GetModule("RHIModule"));
    Module::Unregister(Module::GetModule("PlatformModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("UI headless frames passed\n");
    return 0;
}
