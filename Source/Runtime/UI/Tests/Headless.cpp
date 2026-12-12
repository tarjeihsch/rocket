#undef NDEBUG

#include <cassert>
#include <cstdio>
#include <vector>

#include <Asset.h>
#include <Graphics.h>
#include <GraphicsModule.h>
#include <GraphicsUtils.h>
#include <Module.h>
#include <TickScheduler.h>
#include <UI.h>
#include <UIGlobals.h>

namespace
{
    constexpr u32 Width = 128;
    constexpr u32 Height = 128;
    constexpr u32 MaxFrames = 600;

    struct Pixel
    {
        u8 r = 0;
        u8 g = 0;
        u8 b = 0;
    };

    struct ReadbackFrame
    {
        std::vector<Pixel> pixels;

        Pixel At(u32 x, u32 y) const
        {
            return pixels[static_cast<size_t>(y) * Width + x];
        }
    };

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

    // An overlay declared before a window still draws over it.
    void DeclareLayered(float)
    {
        g_ui_theme.window_color = Vector4(0.0f, 0.0f, Half, 1.0f);
        UI::BeginOverlay("Over", MakeRootLayout(16.0f, 16.0f, { UISizing::Fixed, 24.0f }, { UISizing::Fixed, 24.0f }));
        UI::EndPanel();

        g_ui_theme.window_color = Vector4(0.0f, Half, 0.0f, 1.0f);
        g_ui_theme.window_position = Vector2(0.0f, 0.0f);
        UI::SetNextSize({ UISizing::Fixed, 64.0f }, { UISizing::Fixed, 64.0f });
        UI::BeginWindow("Under");
        UI::EndWindow();
    }

    bool IsOverlayColor(Pixel pixel)
    {
        return pixel.r == 0 && pixel.g == 0 && IsNear(pixel.b, HalfEncoded);
    }

    Graphics::Array<u8> g_readback;

    // Before the UI draws.
    void ClearBackBuffer(float)
    {
        Graphics::Device device;
        const Graphics::ColorAttachment target = { device.Backbuffer(), Graphics::LoadOp::Clear };

        Graphics::RasterPassDesc desc;
        desc.color_attachments = { &target, 1 };

        Graphics::CommandList list = device.CreateCommandList();
        list.AddRasterPass("Clear", desc, [](Graphics::RasterPass&)
        {
        });
        device.Submit({ &list, 1 });
    }

    // After the UI draws, before the frame is presented.
    void CopyBackBuffer(float)
    {
        Graphics::Device device;

        Graphics::CommandList list = device.CreateCommandList();
        list.Copy(device.Backbuffer(), g_readback);
        device.Submit({ &list, 1 });
    }

    ReadbackFrame ReadBack()
    {
        TickScheduler::Run(0.0f);
        Graphics::Device device;
        device.WaitIdle();

        const u8* pixels = g_readback.host;

        ReadbackFrame image;
        image.pixels.resize(static_cast<size_t>(Width) * Height);
        for (size_t pixel = 0; pixel < image.pixels.size(); ++pixel)
        {
            const u8* bgra = pixels + pixel * 4;
            image.pixels[pixel] = { bgra[2], bgra[1], bgra[0] };
        }
        return image;
    }

    ReadbackFrame ReadDrawnUI()
    {
        for (u32 attempt = 0; attempt < MaxFrames; ++attempt)
        {
            const ReadbackFrame image = ReadBack();
            if (!IsBlack(image.At(28, 28)))
            {
                return image;
            }
        }

        assert(false && "The UI never drew");
        return {};
    }

    bool HasText(const ReadbackFrame& image)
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

int main()
{
    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("PlatformModule"));
    Module::Register(Module::GetModule("RHIModule"));

    Graphics_SetBackBufferExtent(Width, Height);
    Module::Register(Module::GetModule("GraphicsModule"));
    Module::Register(Module::GetModule("AssetModule"));
    AssetManager::Get().MountCooked(false);

    Graphics::Device device;
    g_readback = Graphics::Malloc<u8>(device, static_cast<u64>(Width) * Height * 4, Graphics::MemoryUsage::HostReadback, "UIReadback");
    TickScheduler::Register(TickScheduler::Stage::Render, -20, "UIHeadlessClear", ClearBackBuffer);
    TickScheduler::Register(TickScheduler::Stage::Render, -5, "UIHeadlessCopy", CopyBackBuffer);
    Module::Register(Module::GetModule("UIModule"));

    const u64 font = AssetManager::Get().FindId("Rocket/Fonts/Roboto-Regular.font");
    assert(font != 0);
    AssetManager::Get().Pin(font);
    assert(AssetManager::Get().LoadNow(font));
    g_ui_theme.font = font;

    TickScheduler::Register(TickScheduler::Stage::Simulation, 0, "UIHeadlessDeclare", DeclareUI);

    ReadbackFrame image = ReadDrawnUI();

    const Pixel fill = image.At(28, 28);
    assert(IsNear(fill.r, HalfEncoded) && fill.g == 0 && fill.b == 0);
    assert(IsBlack(image.At(4, 4)) && IsBlack(image.At(56, 28)) && IsBlack(image.At(124, 124)));

    const Pixel child = image.At(76, 20);
    assert(child.r == 0 && IsNear(child.g, HalfEncoded) && child.b == 0);
    assert(IsBlack(image.At(100, 20)) && IsBlack(image.At(76, 44)));

    for (u32 attempt = 0; attempt < MaxFrames && !HasText(image); ++attempt)
    {
        image = ReadBack();
    }

    assert(HasText(image));

    TickScheduler::Unregister("UIHeadlessDeclare");
    TickScheduler::Register(TickScheduler::Stage::Simulation, 0, "UIHeadlessDeclare", DeclareLayered);

    for (u32 attempt = 0; attempt < MaxFrames && !IsOverlayColor(image.At(28, 28)); ++attempt)
    {
        image = ReadBack();
    }

    assert(IsOverlayColor(image.At(28, 28)));

    const Pixel window = image.At(56, 56);
    assert(!IsBlack(window) && !IsOverlayColor(window));

    TickScheduler::Unregister("UIHeadlessDeclare");
    AssetManager::Get().Unpin(font);

    Module::Unregister(Module::GetModule("UIModule"));
    TickScheduler::Unregister("UIHeadlessCopy");
    TickScheduler::Unregister("UIHeadlessClear");
    Graphics::Free(device, g_readback);

    Module::Unregister(Module::GetModule("AssetModule"));
    Module::Unregister(Module::GetModule("GraphicsModule"));
    Module::Unregister(Module::GetModule("RHIModule"));
    Module::Unregister(Module::GetModule("PlatformModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("UI headless frames passed\n");
    return 0;
}
