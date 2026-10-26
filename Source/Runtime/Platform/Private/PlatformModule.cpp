#include <PlatformModule.h>

#include <Application.h>
#include <Input/Input.hpp>
#include <Module.h>
#include <TickScheduler.h>

static void TickPumpMessages(float delta_time)
{
    Application::Get().PumpMessageQueue();
}

// Retires the input of the frame once everything has read it.
static void TickInputPostUpdate(float delta_time)
{
    Input::Internal::PostUpdate(delta_time);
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
        TickScheduler::Register(TickScheduler::Stage::PostSimulation, 0, "InputPostUpdate", TickInputPostUpdate);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("InputPostUpdate");
        TickScheduler::Unregister("PumpMessages");

        Application::Get().Shutdown();
    }
};

IModule* GetPlatformModule()
{
    static PlatformModule module;
    return &module;
}
