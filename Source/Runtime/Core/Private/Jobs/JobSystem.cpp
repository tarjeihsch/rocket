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
// calls are the jobs that ran this frame. Threads marks when each job ran, on a track
// per thread: the one that initialized the job system on track 0, and worker N on
// track N + 1. A job that helps while it waits holds the jobs it ran.
DECLARE_STAT_GROUP(Jobs, "Jobs");
DECLARE_TIMELINE_STAT(Threads, "Threads", Jobs);
DECLARE_CYCLE_STAT(Execute, "Execute", Jobs);
DECLARE_CYCLE_STAT(HelpUntil, "Help Until", Jobs);
DECLARE_COUNTER_STAT(Scheduled, "Scheduled", Jobs);
DECLARE_COUNTER_STAT(RunOnCaller, "Run On Caller", Jobs);
DECLARE_COUNTER_STAT(WorkerWakes, "Worker Wake-ups", Jobs);
DECLARE_COUNTER_STAT(EmptyWakes, "Empty Wake-ups", Jobs);

namespace
{
    // How long a waiting thread keeps yielding to look for a job before it sleeps.
    constexpr Timespan Spin_Duration = Timespan::FromMilliseconds(20);
    constexpr size_t Lane_Count = static_cast<size_t>(JobLane::Count);
    constexpr u32 No_Track = UINT32_MAX;

    thread_local bool T_Is_Worker = false;
    thread_local u32 T_Track = No_Track;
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
        T_Track = GetId() + 1;
    }

    void OnStop() override
    {
        T_Is_Worker = false;
        T_Track = No_Track;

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

struct Context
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
    MulticastDelegate<void()>               OnWait;
};

JobSystem& JobSystem::Get()
{
    static JobSystem Instance;
    return Instance;
}

JobSystem::JobSystem()
    : M_Context(std::make_unique<Context>())
{
}

JobSystem::~JobSystem()
{
    Shutdown();
}

void JobSystem::Init(const uint32_t P_Worker_Count)
{
    ensure(!M_Context->Initialized.load(), "JobSystem is already initialized");
    if (M_Context->Initialized.load())
    {
        return;
    }

    u32 Worker_Count = P_Worker_Count;

    if (Worker_Count == 0)
    {
        const uint32_t Hardware_Count = Math::Min(8u, std::thread::hardware_concurrency());
        Worker_Count = Hardware_Count > 1 ? Hardware_Count - 1 : 1;
    }

    {
        std::lock_guard<std::mutex> Lock(M_Context->Mutex);
        M_Context->Stopping = false;
    }

    // The thread that initializes the job system is the one that runs the Main lane.
    T_Track = 0;

    M_Context->Initialized.store(true);
    M_Context->Pool = std::make_unique<ThreadPool<JobWorker>>(Worker_Count, *this);

    SET_TIMELINE_TRACK_COUNT(Threads, M_Context->Pool->Size() + 1);
}

void JobSystem::Shutdown()
{
    if (!M_Context->Initialized.load())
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
    const uint32_t Live_Tasks = M_Context->Tasks.exchange(0);
    ensure(Live_Tasks == 0, "%u tasks were still suspended when the JobSystem shut down", Live_Tasks);

    {
        std::lock_guard<std::mutex> Lock(M_Context->Mutex);
        M_Context->Stopping = true;
    }

    M_Context->Ready.notify_all();

    // Thread::Stop only asks a thread to stop and joins it. A sleeping worker
    // has to be woken first, which the flag and notify above do.
    M_Context->Pool.reset();
    M_Context->Initialized.store(false);

    // The workers have flushed their frames to the shared lists by now.
    JobFrames::Trim();
}

void JobSystem::Schedule(const Job& P_Job, const JobLane P_Lane)
{
    Schedule(std::span<const Job>(&P_Job, 1), P_Lane);
}

void JobSystem::Schedule(const std::span<const Job> P_Jobs, const JobLane P_Lane)
{
    ensure(M_Context->Initialized.load(), "Job scheduled while the JobSystem is not running");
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
    M_Context->Pending.fetch_add(Job_Count, std::memory_order_relaxed);

    ADD_COUNTER_STAT(Scheduled, static_cast<i32>(Job_Count));

    {
        std::lock_guard<std::mutex> Lock(M_Context->Mutex);
        std::deque<Job>& Queue = M_Context->Lanes[static_cast<size_t>(P_Lane)];
        Queue.insert(Queue.end(), P_Jobs.begin(), P_Jobs.end());
    }

    // The lane has no sleepers to wake: the Main lane is pumped by its owner.
    if (P_Lane != JobLane::Worker)
    {
        return;
    }

    // A worker increments Sleepers under the lock before it waits, so one that
    // went to sleep before the push above is counted here.
    const uint32_t Wake_Count = Math::Min(Job_Count, M_Context->Sleepers.load());

    ADD_COUNTER_STAT(WorkerWakes, static_cast<i32>(Wake_Count));

    for (uint32_t Index = 0; Index < Wake_Count; ++Index)
    {
        M_Context->Ready.notify_one();
    }
}

bool JobSystem::RunOne(const JobLane P_Lane)
{
    Job Current;

    {
        std::lock_guard<std::mutex> Lock(M_Context->Mutex);
        std::deque<Job>& Queue = M_Context->Lanes[static_cast<size_t>(P_Lane)];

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

    u64 Idle_Since = 0;
    bool Idle = false;

    while (!P_Done(P_Context))
    {
        if (RunOne(JobLane::Main) || RunOne(JobLane::Worker))
        {
            Idle = false;
            continue;
        }

        if (T_Track == 0 && M_Context->OnWait.IsBound())
        {
            M_Context->OnWait.Broadcast();

            if (RunOne(JobLane::Main))
            {
                Idle = false;
                continue;
            }
        }

        const u64 Now = Clock::GetTicks();

        if (!Idle)
        {
            Idle = true;
            Idle_Since = Now;
        }

        if (Clock::GetDelta(Idle_Since, Now) < Spin_Duration)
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
    M_Context->Tasks.fetch_add(1, std::memory_order_relaxed);
}

MulticastDelegate<void()>& JobSystem::OnWait()
{
    return M_Context->OnWait;
}

void JobSystem::TaskFinished()
{
    const uint32_t Previous = M_Context->Tasks.fetch_sub(1, std::memory_order_relaxed);
    ensure(Previous > 0, "More tasks finished than were started");
}

uint32_t JobSystem::GetTaskCount() const
{
    return M_Context->Tasks.load(std::memory_order_acquire);
}

uint32_t JobSystem::GetWorkerCount() const
{
    return M_Context->Pool ? M_Context->Pool->Size() : 0;
}

uint32_t JobSystem::GetPendingCount() const
{
    return M_Context->Pending.load(std::memory_order_acquire);
}

bool JobSystem::IsWorkerThread()
{
    return T_Is_Worker;
}

void JobSystem::RunWorker()
{
    std::deque<Job>& Queue = M_Context->Lanes[static_cast<size_t>(JobLane::Worker)];

    for (;;)
    {
        Job Current;

        {
            std::unique_lock<std::mutex> Lock(M_Context->Mutex);

            if (Queue.empty() && !M_Context->Stopping)
            {
                M_Context->Sleepers.fetch_add(1);
                M_Context->Ready.wait(Lock);

                // Another thread took the job first, or the wake-up was spurious.
                while (Queue.empty() && !M_Context->Stopping)
                {
                    ADD_COUNTER_STAT(EmptyWakes, 1);
                    M_Context->Ready.wait(Lock);
                }

                M_Context->Sleepers.fetch_sub(1);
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
        SCOPE_TIMELINE_COUNTER(Threads, T_Track);

        P_Job.Function(P_Job.Data);
    }

    M_Context->Pending.fetch_sub(1, std::memory_order_acq_rel);
}
