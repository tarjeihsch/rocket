#undef NDEBUG

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>

#include <Asset.h>
#include <CVar.h>
#include <Event.h>
#include <Graphics.h>
#include <GraphicsModule.h>
#include <Hash.h>
#include <Log.h>
#include <Module.h>
#include <Platform.h>
#include <TickScheduler.h>
#include <UI.h>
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

    const UIId Seed = HashName("UI");
    const UIId FieldWindow = HashName("Field", Seed);
    const UIId Field = HashName("#field", HashName("Name", FieldWindow));
    const UIId ConsoleOverlay = HashName("Console", Seed);

    std::string g_field;

    void DeclareField(float)
    {
        UI::BeginWindow("Field");
        UI::InputText("Name", &g_field);
        UI::EndWindow();
    }

    void PushKey(EventType type, Key key)
    {
        Event event = {};
        event.type = type;
        event.key.value = key;
        Input_PushEvent(&event);
    }

    void PushText(const char* text)
    {
        Event event = {};
        event.type = EventType::TextInput;
        std::strncpy(event.text.value.buffer, text, sizeof(event.text.value.buffer) - 1);
        Input_PushEvent(&event);
    }

    // A frame long enough for the console to slide all the way.
    void RunFrame()
    {
        TickScheduler::Run(1.0f);
    }

    void PressGrave()
    {
        PushKey(EventType::KeyDown, Key::Grave);
        RunFrame();
        PushKey(EventType::KeyUp, Key::Grave);
        RunFrame();
    }

    size_t DrawIndex(UIId id)
    {
        const auto& order = g_ui_context.draw_order;
        const auto found = std::ranges::find_if(order, [id](const UINode* node)
        {
            return node->id == id;
        });

        return static_cast<size_t>(found - order.begin());
    }

    // The open console draws over the windows and takes the keys from a text field being edited.
    void CheckConsoleFocus()
    {
        TickScheduler::Register(TickScheduler::Stage::Simulation, 0, "EngineScriptsField", DeclareField);
        RunFrame();

        g_ui_context.active = Field;
        PushText("ab");
        RunFrame();
        assert(g_field == "ab");

        PressGrave();
        assert(g_ui_context.elements.contains(ConsoleOverlay));
        assert(g_ui_context.active == InvalidUIId);

        g_ui_context.active = Field;
        PushText("cd");
        RunFrame();
        assert(g_field == "ab");

        assert(g_ui_context.elements.at(ConsoleOverlay).layer == UIOverlayLayer);
        assert(DrawIndex(ConsoleOverlay) > DrawIndex(FieldWindow) && DrawIndex(ConsoleOverlay) < g_ui_context.draw_order.size());

        PressGrave();
        RunFrame();
        assert(!g_ui_context.elements.contains(ConsoleOverlay));

        PushText("ef");
        RunFrame();
        assert(g_field == "abef");

        g_ui_context.active = InvalidUIId;
        TickScheduler::Unregister("EngineScriptsField");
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

    CheckConsoleFocus();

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
