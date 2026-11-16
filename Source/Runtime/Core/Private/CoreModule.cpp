#include <CoreModule.h>

#include <Jobs/JobSystem.h>
#include <Module.h>
#include <Stats.h>
#include <TickScheduler.h>

// Read once a frame and not where they change: those counts change outside any lock, so
// the last thread to record one could leave an old value showing for as long as nothing
// else happens.
DECLARE_STAT_GROUP_EXTERN(Jobs);
DECLARE_FLOAT_STAT(Pending, "Pending", Jobs);
DECLARE_FLOAT_STAT(LiveTasks, "Live Tasks", Jobs);

static void TickMainThread(float delta_time)
{
    // Runs the main lane's jobs queued before the tick, and no more than that, so a job
    // that queues another for the main thread runs it in a later tick.
    JobSystem& jobs = JobSystem::Get();

    SET_FLOAT_STAT(Pending, static_cast<float>(jobs.GetPendingCount()));
    SET_FLOAT_STAT(LiveTasks, static_cast<float>(jobs.GetTaskCount()));

    uint32_t budget = jobs.GetPendingCount();

    while (budget > 0 && jobs.RunOne(JobLane::Main))
    {
        --budget;
    }
}

// The job system that runs the engine's asynchronous work, and the tick that runs the
// jobs of its main lane. Registered before any module that schedules work.
class CoreModule final : public IModule
{
public:
    using IModule::IModule;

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

DECLARE_MODULE(CoreModule);
