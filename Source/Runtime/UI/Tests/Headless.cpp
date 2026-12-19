#undef NDEBUG

#include <cassert>
#include <cstdio>
#include <vector>

#include <Asset.h>
#include <Graphics.h>
#include <GraphicsModule.h>
#include <GraphicsUtils.h>
#include <Math/MathUtils.h>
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
    Graphics::Image g_world_depth;
    bool g_render_world = false;
    bool g_world_use_depth = true;

    // World panels tested against a reversed-Z depth buffer cleared to 0.5 (z = 2.0 with near = 1.0):
    // - Two overlapping centered panels at z = 1.2 (translucent blue, declared first) and z = 1.6 (opaque red, declared second), verifying back-to-front sorting.
    // - A column on the left at z = 1.5 with a green top and blue bottom, verifying Y-up orientation.
    // - A green panel on the right at z = 3.0 (ndc.z = 1/3 < 0.5), verifying depth occlusion.
    void DeclareWorldUI(float)
    {
        constexpr float Scale = 0.01f;
        const Vector3 scale(Scale, Scale, Scale);

        UILayout centered;
        centered.pivot = Vector2(0.5f, 0.5f);
        centered.width = { UISizing::Fixed, 60.0f };
        centered.height = { UISizing::Fixed, 60.0f };

        g_ui_theme.window_color = Vector4(0.0f, 0.0f, Half, 0.5f);
        UI::BeginWorldPanel("NearBlue", Math::TRS(Vector3(0.0f, 0.0f, 1.2f), Quaternion(), scale), centered);
        UI::EndPanel();

        g_ui_theme.window_color = Vector4(Half, 0.0f, 0.0f, 1.0f);
        UI::BeginWorldPanel("FarRed", Math::TRS(Vector3(0.0f, 0.0f, 1.6f), Quaternion(), scale), centered);
        UI::EndPanel();

        UILayout stack;
        stack.pivot = Vector2(0.5f, 0.5f);
        stack.direction = UIDirection::Column;
        g_ui_theme.window_color = Transparent;
        UI::BeginWorldPanel("Orientation", Math::TRS(Vector3(-0.9f, 0.0f, 1.5f), Quaternion(), scale), stack);

        UILayout half_box;
        half_box.width = { UISizing::Fixed, 40.0f };
        half_box.height = { UISizing::Fixed, 40.0f };
        g_ui_theme.window_color = Vector4(0.0f, Half, 0.0f, 1.0f);
        UI::BeginPanel("TopGreen", half_box);
        UI::EndPanel();

        g_ui_theme.window_color = Vector4(0.0f, 0.0f, Half, 1.0f);
        UI::BeginPanel("BottomBlue", half_box);
        UI::EndPanel();
        UI::EndPanel();

        g_ui_theme.window_color = Vector4(0.0f, Half, 0.0f, 1.0f);
        UI::BeginWorldPanel("OccludedRight", Math::TRS(Vector3(1.8f, 0.0f, 3.0f), Quaternion(), scale), centered);
        UI::EndPanel();
    }

    // Before the UI draws.
    void ClearBackBuffer(float)
    {
        Graphics::Device device;
        const Graphics::Image backbuffer = device.Backbuffer();
        const Graphics::ColorAttachment target = { backbuffer, Graphics::LoadOp::Clear };
        const Graphics::DepthAttachment depth = { g_world_depth, Graphics::LoadOp::Clear, Graphics::StoreOp::Store, 0.5f };

        Graphics::RasterPassDesc desc;
        desc.color_attachments = { &target, 1 };
        if (g_render_world && g_world_depth.IsValid())
        {
            desc.depth_attachment = &depth;
        }

        Graphics::CommandList list = device.CreateCommandList();
        list.AddRasterPass("Clear", desc, [](Graphics::RasterPass&)
        {
        });
        device.Submit({ &list, 1 });

        if (g_render_world)
        {
            const Matrix4x4f projection = Math::PerspectiveInfinity(1.5707963f, 1.0f, 1.0f);
            UI::SetWorldView(projection, g_world_use_depth ? g_world_depth : Graphics::Image{});
        }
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
    Graphics::ImageDesc depth_desc;
    depth_desc.width = Width;
    depth_desc.height = Height;
    depth_desc.format = RHI::GPUFormat::D32_FLOAT;
    depth_desc.usage = Graphics::ImageUsage::DepthTarget;
    depth_desc.name = "UIWorldDepth";
    g_world_depth = Graphics::Malloc(device, depth_desc);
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

    // World-space 3D panels: back-to-front blending, Y-up layout, and reversed-Z depth occlusion.
    TickScheduler::Unregister("UIHeadlessDeclare");
    g_render_world = true;
    TickScheduler::Register(TickScheduler::Stage::Simulation, 0, "UIHeadlessDeclare", DeclareWorldUI);

    for (u32 attempt = 0; attempt < MaxFrames; ++attempt)
    {
        image = ReadBack();
        const Pixel center = image.At(Width / 2, Height / 2);
        if (center.r > 0 && center.b > 0)
        {
            break;
        }
    }

    const Pixel center = image.At(Width / 2, Height / 2);
    assert(center.r > 100 && center.g == 0 && center.b > 100);

    // Panel at (-0.9, 0, 1.5) projects to ndc.x = -0.6 -> screen x = 25; top is green, bottom is blue.
    const Pixel top_half = image.At(25, Height / 2 - 8);
    const Pixel bottom_half = image.At(25, Height / 2 + 8);
    assert(top_half.r == 0 && IsNear(top_half.g, HalfEncoded) && top_half.b == 0);
    assert(bottom_half.r == 0 && bottom_half.g == 0 && IsNear(bottom_half.b, HalfEncoded));

    // Panel at (1.8, 0, 3.0) projects to ndc.x = +0.6 -> screen x = 102, but ndc.z = 1/3 < 0.5 so depth hides it.
    assert(IsBlack(image.At(102, Height / 2)));

    // Without a depth target (the Lua / depthless path), the panel at z = 3.0 is no longer occluded.
    g_world_use_depth = false;
    for (u32 attempt = 0; attempt < MaxFrames && IsBlack(image.At(102, Height / 2)); ++attempt)
    {
        image = ReadBack();
    }
    const Pixel unoccluded = image.At(102, Height / 2);
    assert(unoccluded.r == 0 && IsNear(unoccluded.g, HalfEncoded) && unoccluded.b == 0);

    g_render_world = false;
    TickScheduler::Unregister("UIHeadlessDeclare");
    AssetManager::Get().Unpin(font);

    Module::Unregister(Module::GetModule("UIModule"));
    TickScheduler::Unregister("UIHeadlessCopy");
    TickScheduler::Unregister("UIHeadlessClear");
    Graphics::Free(device, g_world_depth);
    Graphics::Free(device, g_readback);

    Module::Unregister(Module::GetModule("AssetModule"));
    Module::Unregister(Module::GetModule("GraphicsModule"));
    Module::Unregister(Module::GetModule("RHIModule"));
    Module::Unregister(Module::GetModule("PlatformModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("UI headless frames passed\n");
    return 0;
}
