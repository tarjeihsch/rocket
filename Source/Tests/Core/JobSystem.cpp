// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

#include "CoreModule.h"
#include "CVar.h"
#include "Jobs/JobSystem.h"
#include "Module.h"
#include "Stats.h"
#include "TickScheduler.h"

static std::atomic<uint32_t> g_counter{0};

static void Increment(void*)
{
    g_counter.fetch_add(1);
}

static void SleepThenIncrement(void*)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    g_counter.fetch_add(1);
}

// Each job schedules two more until the depth runs out, so the pending count
// has to stay above zero while a parent hands work on to its children.
struct FanOut
{
    uint32_t Depth;
};

static void FanOutJob(void* data)
{
    FanOut* node = static_cast<FanOut*>(data);
    g_counter.fetch_add(1);

    if (node->Depth > 0)
    {
        // The children are leaked on purpose, they live until the test ends.
        FanOut* children = new FanOut[2]{ { node->Depth - 1 }, { node->Depth - 1 } };
        Job jobs[2] = { { &FanOutJob, &children[0] }, { &FanOutJob, &children[1] } };
        JobSystem::Get().Schedule(jobs);
    }
}

struct ThreadReport
{
    std::atomic<uint32_t> OnWorker{0};
    std::atomic<uint32_t> OffWorker{0};
    std::atomic<std::thread::id> Id{};
};

static void ReportThread(void* data)
{
    ThreadReport* report = static_cast<ThreadReport*>(data);

    if (JobSystem::IsWorkerThread())
    {
        report->OnWorker.fetch_add(1);
    }
    else
    {
        report->OffWorker.fetch_add(1);
    }

    report->Id.store(std::this_thread::get_id());
}

static void ScheduleMainJob(void* data)
{
    Job job = { &Increment, nullptr };
    JobSystem::Get().Schedule(job, JobLane::Main);
    g_counter.fetch_add(1);
    (void)data;
}

static void TestManyJobs()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);
    assert(jobs.GetWorkerCount() >= 1);

    g_counter = 0;

    std::vector<Job> batch(1000, Job{ &Increment, nullptr });

    for (int i = 0; i < 100; ++i)
    {
        jobs.Schedule(std::span<const Job>(batch));
    }

    for (int i = 0; i < 1000; ++i)
    {
        jobs.Schedule(Job{ &Increment, nullptr });
    }

    jobs.WaitForIdle();
    assert(jobs.GetPendingCount() == 0);
    assert(g_counter == 101000);

    jobs.Shutdown();
    assert(jobs.GetWorkerCount() == 0);
}

static void TestJobsScheduleJobs()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(3);

    g_counter = 0;

    FanOut root{ 12 };
    jobs.Schedule(Job{ &FanOutJob, &root });
    jobs.WaitForIdle();

    // A full binary tree of depth 12 has 2^13 - 1 nodes.
    assert(g_counter == 8191);
    assert(jobs.GetPendingCount() == 0);

    jobs.Shutdown();
}

static void TestLanes()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(2);

    ThreadReport worker_report;
    ThreadReport main_report;

    for (int i = 0; i < 50; ++i)
    {
        jobs.Schedule(Job{ &ReportThread, &worker_report }, JobLane::Worker);
        jobs.Schedule(Job{ &ReportThread, &main_report }, JobLane::Main);
    }

    // Workers take their lane, but a Main job waits for the pump no matter how long.
    // A job is pending until it returns, so 50 left means the Worker lane is done.
    while (jobs.GetPendingCount() > 50)
    {
        std::this_thread::yield();
    }

    assert(worker_report.OnWorker == 50);

    assert(worker_report.OffWorker == 0);
    assert(main_report.OnWorker == 0);
    assert(main_report.OffWorker == 0);
    assert(jobs.GetPendingCount() == 50);

    uint32_t ran = 0;
    while (jobs.RunOne(JobLane::Main))
    {
        ++ran;
    }

    assert(ran == 50);
    assert(main_report.OffWorker == 50);
    assert(main_report.OnWorker == 0);
    assert(main_report.Id.load() == std::this_thread::get_id());
    assert(!jobs.RunOne(JobLane::Main));
    assert(!JobSystem::IsWorkerThread());

    // A job on a worker can hand work to the Main lane.
    g_counter = 0;
    jobs.Schedule(Job{ &ScheduleMainJob, nullptr });
    jobs.WaitForIdle(); // Also pumps the Main lane.
    assert(g_counter == 2);

    jobs.Shutdown();
}

static void TestShutdownDrains()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(2);

    g_counter = 0;

    for (int i = 0; i < 200; ++i)
    {
        jobs.Schedule(Job{ &SleepThenIncrement, nullptr });
    }

    jobs.Shutdown();
    assert(g_counter == 200);
    assert(jobs.GetPendingCount() == 0);

    // The system can be started again, with the default worker count.
    jobs.Init();
    assert(jobs.GetWorkerCount() >= 1);

    g_counter = 0;
    jobs.Schedule(Job{ &Increment, nullptr });
    jobs.Shutdown();
    assert(g_counter == 1);
}

#if STATS_ENABLED
static const StatBase& FindJobStat(const char* name)
{
    for (const StatBase* stat : Stats::GetStats())
    {
        if (std::strcmp(stat->GetGroup().GetDisplayName(), "Jobs") == 0 && std::strcmp(stat->GetName(), name) == 0)
        {
            return *stat;
        }
    }

    assert(false);
    return *Stats::GetStats()[0];
}

static void TestStats()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(2);

    const StatBase& execute = FindJobStat("Execute");
    const StatBase& help_until = FindJobStat("Help Until");
    const StatBase& scheduled = FindJobStat("Scheduled");
    const StatBase& run_on_caller = FindJobStat("Run On Caller");

    // A group that is off records nothing.
    jobs.Schedule(Job{ &Increment, nullptr });
    jobs.WaitForIdle();
    Stats::EndFrame();
    assert(Stats::GetLast(scheduled) == 0.0);
    assert(Stats::GetCalls(execute) == 0);

    // The group takes its variable at the end of a frame.
    assert(CVarBase::SetFromLine("stats_Jobs true"));
    Stats::EndFrame();

    std::vector<Job> batch(100, Job{ &Increment, nullptr });
    jobs.Schedule(std::span<const Job>(batch));

    for (int i = 0; i < 10; ++i)
    {
        jobs.Schedule(Job{ &Increment, nullptr }, JobLane::Main);
    }

    jobs.WaitForIdle();
    Stats::EndFrame();

    assert(Stats::GetLast(scheduled) == 110.0);
    assert(Stats::GetCalls(execute) == 110);
    assert(Stats::GetCalls(help_until) == 1);

    // Only the caller runs the Main lane, and it can help with the Worker lane too.
    assert(Stats::GetLast(run_on_caller) >= 10.0);
    assert(Stats::GetLast(run_on_caller) <= 110.0);

    // A counter starts again in the next frame.
    Stats::EndFrame();
    assert(Stats::GetLast(scheduled) == 0.0);
    assert(Stats::GetCalls(execute) == 0);

    assert(CVarBase::SetFromLine("stats_Jobs false"));
    Stats::EndFrame();

    jobs.Shutdown();
}

// The core module's tick reads the counts at the start of a frame, before it pumps the
// Main lane.
static void TestStatsPerFrame()
{
    JobSystem& jobs = JobSystem::Get();
    Module::GetModule("CoreModule")->Init();

    const StatBase& pending = FindJobStat("Pending");
    const StatBase& live_tasks = FindJobStat("Live Tasks");

    assert(CVarBase::SetFromLine("stats_Jobs true"));
    Stats::EndFrame();

    jobs.TaskStarted();
    jobs.Schedule(Job{ &Increment, nullptr }, JobLane::Main);

    TickScheduler::Run(0.0f);
    assert(Stats::GetLast(pending) == 1.0);
    assert(Stats::GetLast(live_tasks) == 1.0);

    jobs.TaskFinished();

    TickScheduler::Run(0.0f);
    assert(Stats::GetLast(pending) == 0.0);
    assert(Stats::GetLast(live_tasks) == 0.0);

    assert(CVarBase::SetFromLine("stats_Jobs false"));
    Stats::EndFrame();

    Module::GetModule("CoreModule")->Shutdown();
}
#endif

int main()
{
    TestManyJobs();
    TestJobsScheduleJobs();
    TestLanes();
    TestShutdownDrains();

#if STATS_ENABLED
    TestStats();
    TestStatsPerFrame();
#endif

    return 0;
}
