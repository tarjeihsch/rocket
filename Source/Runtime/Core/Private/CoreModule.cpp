#include <CoreModule.h>

#include <Jobs/JobSystem.h>
#include <Module.h>
#include <TickScheduler.h>

static void TickMainThread(float delta_time)
{
    // Runs the main lane's jobs queued before the tick, and no more than that, so a job
    // that queues another for the main thread runs it in a later tick.
    JobSystem& jobs = JobSystem::Get();

    uint32_t budget = jobs.GetPendingCount();

    while (budget > 0 && jobs.RunOne(JobLane::Main))
    {
        --budget;
    }
}

class CoreModule final : public IModule
{
public:
    std::string_view GetName() const override
    {
        return "CoreModule";
    }

    void Init() override
    {
        JobSystem::Get().Init();

        // The jobs handed back to the main thread run after the OS queue is pumped and
        // before anything reads the frame, so a load that finishes sees the same frame
        // as the rest.
        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 10, "Coroutines", TickMainThread);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("Coroutines");

        JobSystem::Get().Shutdown();
    }
};

IModule* GetCoreModule()
{
    static CoreModule module;
    return &module;
}
