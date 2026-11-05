#include "Jobs/JobSystem.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <format>
#include <mutex>
#include <thread>

#include "Assertion.h"
#include "Jobs/FrameAllocator.h"
#include "Math/MathTypes.h"
#include "Stats.h"
#include "Utils/Thread.h"

// Times are summed over every thread that runs jobs, so Execute can be longer than
// the frame. A job that helps while it waits also includes the jobs it ran. Execute's
// calls are the jobs that ran this frame.
DECLARE_STAT_GROUP(Jobs, "Jobs");
DECLARE_CYCLE_STAT(Execute, "Execute", Jobs);
DECLARE_CYCLE_STAT(HelpUntil, "Help Until", Jobs);
DECLARE_COUNTER_STAT(Scheduled, "Scheduled", Jobs);
DECLARE_COUNTER_STAT(RunOnCaller, "Run On Caller", Jobs);
DECLARE_COUNTER_STAT(WorkerWakes, "Worker Wake-ups", Jobs);

namespace
{
    constexpr size_t Lane_Count = static_cast<size_t>(JobLane::Count);

    // How long a waiting thread keeps yielding to look for a job before it sleeps.
    constexpr std::chrono::milliseconds Spin_Duration(20);

    thread_local bool T_Is_Worker = false;
}

class JobWorker : public Thread
{
public:
    JobWorker(const uint32_t P_Id, JobSystem& P_System)
        : Thread(P_Id, std::format("Job Worker {}", P_Id))
        , M_System(P_System)
    {
    }

protected:
    void OnStart() override
    {
        T_Is_Worker = true;
    }

    void OnStop() override
    {
        T_Is_Worker = false;

        // So the frames this thread has cached stay available to the others.
        JobFrames::FlushThreadCache();
    }

    void Run() override
    {
        M_System.RunWorker();
    }

private:
    JobSystem& M_System;
};

struct JobSystem::Impl
{
    std::mutex                              Mutex;
    std::condition_variable                 Ready;
    std::deque<Job>                         Lanes[Lane_Count]; // Guarded by Mutex.
    bool                                    Stopping = false;  // Guarded by Mutex.

    // Read after the queue lock is released, to skip the wake-up when every worker is busy.
    std::atomic<uint32_t>                   Sleepers{0};

    // Incremented before a job is queued and decremented after it returns, so a
    // job that schedules more work keeps the count above zero.
    std::atomic<uint32_t>                   Pending{0};

    // Spawned tasks that have not finished.
    std::atomic<uint32_t>                   Tasks{0};

    std::atomic<bool>                       Initialized{false};
    std::unique_ptr<ThreadPool<JobWorker>>  Pool;
};

JobSystem& JobSystem::Get()
{
    static JobSystem Instance;
    return Instance;
}

JobSystem::JobSystem()
    : M_Impl(std::make_unique<Impl>())
{
}

JobSystem::~JobSystem()
{
    Shutdown();
}

void JobSystem::Init(const uint32_t P_Worker_Count)
{
    Impl& State = *M_Impl;

    ensure(!State.Initialized.load(), "JobSystem is already initialized");
    if (State.Initialized.load())
    {
        return;
    }

    uint32_t Worker_Count = P_Worker_Count;

    if (Worker_Count == 0)
    {
        const uint32_t Hardware_Count = std::thread::hardware_concurrency();
        Worker_Count = Hardware_Count > 1 ? Hardware_Count - 1 : 1;
    }

    {
        std::lock_guard<std::mutex> Lock(State.Mutex);
        State.Stopping = false;
    }

    State.Initialized.store(true);
    State.Pool = std::make_unique<ThreadPool<JobWorker>>(Worker_Count, *this);
}

void JobSystem::Shutdown()
{
    Impl& State = *M_Impl;

    if (!State.Initialized.load())
    {
        return;
    }

    // Joining a worker from itself would never return.
    const bool On_Worker = IsWorkerThread();
    ensure(!On_Worker, "JobSystem::Shutdown called from a worker");
    if (On_Worker)
    {
        return;
    }

    // Jobs can still schedule more work while this drains, so the system keeps
    // accepting jobs until nothing is left.
    WaitForIdle();

    // Whatever suspended tasks are left are waiting for something that will not
    // happen now, because nothing is scheduled. Their frames are lost.
    const uint32_t Live_Tasks = State.Tasks.exchange(0);
    ensure(Live_Tasks == 0, "%u tasks were still suspended when the JobSystem shut down", Live_Tasks);

    {
        std::lock_guard<std::mutex> Lock(State.Mutex);
        State.Stopping = true;
    }

    State.Ready.notify_all();

    // Thread::Stop only asks a thread to stop and joins it. A sleeping worker
    // has to be woken first, which the flag and notify above do.
    State.Pool.reset();
    State.Initialized.store(false);

    // The workers have flushed their frames to the shared lists by now.
    JobFrames::Trim();
}

void JobSystem::Schedule(const Job& P_Job, const JobLane P_Lane)
{
    Schedule(std::span<const Job>(&P_Job, 1), P_Lane);
}

void JobSystem::Schedule(const std::span<const Job> P_Jobs, const JobLane P_Lane)
{
    Impl& State = *M_Impl;

    ensure(State.Initialized.load(), "Job scheduled while the JobSystem is not running");
    ensure(P_Lane < JobLane::Count, "Invalid job lane %u", static_cast<uint32_t>(P_Lane));

    if (P_Jobs.empty() || P_Lane >= JobLane::Count)
    {
        return;
    }

    for (const Job& Scheduled : P_Jobs)
    {
        ensure(Scheduled.Function != nullptr, "Job has no function");
    }

    const uint32_t Job_Count = static_cast<uint32_t>(P_Jobs.size());
    State.Pending.fetch_add(Job_Count, std::memory_order_relaxed);

    ADD_COUNTER_STAT(Scheduled, static_cast<i32>(Job_Count));

    {
        std::lock_guard<std::mutex> Lock(State.Mutex);
        std::deque<Job>& Queue = State.Lanes[static_cast<size_t>(P_Lane)];
        Queue.insert(Queue.end(), P_Jobs.begin(), P_Jobs.end());
    }

    // The lane has no sleepers to wake: the Main lane is pumped by its owner.
    if (P_Lane != JobLane::Worker)
    {
        return;
    }

    // A worker increments Sleepers under the lock before it waits, so one that
    // went to sleep before the push above is counted here.
    const uint32_t Wake_Count = Math::Min(Job_Count, State.Sleepers.load());

    ADD_COUNTER_STAT(WorkerWakes, static_cast<i32>(Wake_Count));

    for (uint32_t Index = 0; Index < Wake_Count; ++Index)
    {
        State.Ready.notify_one();
    }
}

bool JobSystem::RunOne(const JobLane P_Lane)
{
    Impl& State = *M_Impl;

    ensure(P_Lane < JobLane::Count, "Invalid job lane %u", static_cast<uint32_t>(P_Lane));
    if (P_Lane >= JobLane::Count)
    {
        return false;
    }

    Job Current;

    {
        std::lock_guard<std::mutex> Lock(State.Mutex);
        std::deque<Job>& Queue = State.Lanes[static_cast<size_t>(P_Lane)];

        if (Queue.empty())
        {
            return false;
        }

        Current = Queue.front();
        Queue.pop_front();
    }

    ADD_COUNTER_STAT(RunOnCaller, 1);

    Execute(Current);
    return true;
}

void JobSystem::WaitForIdle()
{
    // A worker would be waiting for the job it is running.
    const bool On_Worker = IsWorkerThread();
    ensure(!On_Worker, "JobSystem::WaitForIdle called from a worker");
    if (On_Worker)
    {
        return;
    }

    HelpUntil([](const void* P_System)
    {
        return static_cast<const JobSystem*>(P_System)->GetPendingCount() == 0;
    }, this);
}

void JobSystem::HelpUntil(bool (*P_Done)(const void* P_Context), const void* P_Context)
{
    SCOPE_CYCLE_COUNTER(HelpUntil);

    std::chrono::steady_clock::time_point Idle_Since;
    bool Idle = false;

    while (!P_Done(P_Context))
    {
        if (RunOne(JobLane::Main) || RunOne(JobLane::Worker))
        {
            Idle = false;
            continue;
        }

        const std::chrono::steady_clock::time_point Now = std::chrono::steady_clock::now();

        if (!Idle)
        {
            Idle = true;
            Idle_Since = Now;
        }

        if (Now - Idle_Since < Spin_Duration)
        {
            std::this_thread::yield();
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
}

void JobSystem::TaskStarted()
{
    M_Impl->Tasks.fetch_add(1, std::memory_order_relaxed);
}

void JobSystem::TaskFinished()
{
    const uint32_t Previous = M_Impl->Tasks.fetch_sub(1, std::memory_order_relaxed);
    ensure(Previous > 0, "More tasks finished than were started");
}

uint32_t JobSystem::GetTaskCount() const
{
    return M_Impl->Tasks.load(std::memory_order_acquire);
}

uint32_t JobSystem::GetWorkerCount() const
{
    return M_Impl->Pool ? M_Impl->Pool->Size() : 0;
}

uint32_t JobSystem::GetPendingCount() const
{
    return M_Impl->Pending.load(std::memory_order_acquire);
}

bool JobSystem::IsWorkerThread()
{
    return T_Is_Worker;
}

void JobSystem::RunWorker()
{
    Impl& State = *M_Impl;
    std::deque<Job>& Queue = State.Lanes[static_cast<size_t>(JobLane::Worker)];

    for (;;)
    {
        Job Current;

        {
            std::unique_lock<std::mutex> Lock(State.Mutex);

            if (Queue.empty() && !State.Stopping)
            {
                State.Sleepers.fetch_add(1);
                State.Ready.wait(Lock, [&] { return !Queue.empty() || State.Stopping; });
                State.Sleepers.fetch_sub(1);
            }

            // Only stopping with nothing left to run gets here empty.
            if (Queue.empty())
            {
                return;
            }

            Current = Queue.front();
            Queue.pop_front();
        }

        Execute(Current);
    }
}

void JobSystem::Execute(const Job& P_Job)
{
    {
        SCOPE_CYCLE_COUNTER(Execute);

        P_Job.Function(P_Job.Data);
    }

    M_Impl->Pending.fetch_sub(1, std::memory_order_acq_rel);
}
