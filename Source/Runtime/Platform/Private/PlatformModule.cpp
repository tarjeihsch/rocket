#include <PlatformModule.h>

#include <Application.h>
#include <Module.h>
#include <TickScheduler.h>

static void TickPumpMessages(float delta_time)
{
    Application::Get().PumpMessageQueue();
}

class PlatformModule final : public IModule
{
public:
    std::string_view GetName() const override
    {
        return "PlatformModule";
    }

    void Init() override
    {
        Application::Get().Initialize();

        // The platform owns the queue, so it is pumped before anything reads the frame.
        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 0, "PumpMessages", TickPumpMessages);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("PumpMessages");

        Application::Get().Shutdown();
    }
};

IModule* GetPlatformModule()
{
    static PlatformModule module;
    return &module;
}
