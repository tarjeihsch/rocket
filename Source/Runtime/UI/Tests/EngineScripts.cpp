#undef NDEBUG

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <string>

#include <Asset.h>
#include <CVar.h>
#include <Graphics.h>
#include <GraphicsModule.h>
#include <Log.h>
#include <Module.h>
#include <TickScheduler.h>
#include <UIGlobals.h>

namespace
{
    // Room for the scripts' fonts to load.
    constexpr u32 MaxFrames = 600;

    std::string g_errors;

    void CaptureLog(Log::Level level, const char* message)
    {
        if (level == Log::Level::Error)
        {
            g_errors += message;
        }

        std::fputs(message, level == Log::Level::Error ? stderr : stdout);
    }

    bool HasTextQuads()
    {
        return std::ranges::any_of(g_ui_context.quads, [](const UIQuadData& quad) { return quad.kind == UIQuadKind::Text; });
    }
}

// Starts the modules a game starts, without a window, and runs the console and the stats overlay
// the UI module starts, from the scripts cooked beside the test.
int main()
{
    Log::SetSink(CaptureLog);

    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("PlatformModule"));
    Module::Register(Module::GetModule("RHIModule"));

    Graphics_SetBackBufferExtent(640, 480);
    Module::Register(Module::GetModule("GraphicsModule"));
    Module::Register(Module::GetModule("AssetModule"));
    AssetManager::Get().MountCooked(false);
    Module::Register(Module::GetModule("VMModule"));
    Module::Register(Module::GetModule("UIModule"));

    // The closed console and the overlay with every group off draw nothing.
    for (u32 frame = 0; frame < 10; ++frame)
    {
        TickScheduler::Run(0.0f);
    }

    assert(g_ui_context.quads.empty());

    CVarBase* stats = CVarBase::Find("stats_Tick");
    assert(stats != nullptr && stats->SetString("1"));

    for (u32 frame = 0; frame < MaxFrames && !HasTextQuads(); ++frame)
    {
        TickScheduler::Run(0.0f);
    }

    assert(HasTextQuads());

    stats->Reset();

    Module::Unregister(Module::GetModule("UIModule"));
    Module::Unregister(Module::GetModule("VMModule"));
    Module::Unregister(Module::GetModule("AssetModule"));
    Module::Unregister(Module::GetModule("GraphicsModule"));
    Module::Unregister(Module::GetModule("RHIModule"));
    Module::Unregister(Module::GetModule("PlatformModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    Log::SetSink(nullptr);

    if (!g_errors.empty())
    {
        std::fprintf(stderr, "Errors were logged:\n%s", g_errors.c_str());
        return 1;
    }

    std::printf("UI engine scripts passed\n");
    return 0;
}
