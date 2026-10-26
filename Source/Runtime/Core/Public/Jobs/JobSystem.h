#pragma once

#include <cstdint>
#include <memory>
#include <span>

// A job is a function and one pointer of data. Keeping it a plain pair means
// scheduling never allocates, and a coroutine resume fits the same shape: Data
// is the coroutine handle's address and Function resumes it.
//
// The job system does not know when the work behind a job is finished, only
// when Function returns. Anything that has to signal completion, such as a task
// that can suspend, does so itself.
struct Job
{
    void (*Function)(void* P_Data);
    void* Data;
};

enum class JobLane : uint8_t
{
    Worker, // Run by any worker thread.
    Main,   // Run by whoever calls RunOne for it, normally the application loop.
    Count
};

// Init, Shutdown and WaitForIdle are meant for the thread that owns the system,
// usually the main thread. Schedule and RunOne can be called from anywhere.
//
// Workers must never block on other jobs. Waiting is done with a continuation,
// so a job that needs a result schedules what comes next instead.
class JobSystem
{
public:
    static JobSystem& Get();

    ~JobSystem();

    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    // With a count of 0 the system leaves one hardware thread for the caller,
    // who is expected to pump the Main lane.
    void Init(uint32_t P_Worker_Count = 0);

    // Runs everything that is scheduled, then joins the workers. It can be
    // followed by another Init.
    void Shutdown();

    void Schedule(const Job& P_Job, JobLane P_Lane = JobLane::Worker);

    // Takes the queue lock and wakes sleeping workers once for the whole batch.
    void Schedule(std::span<const Job> P_Jobs, JobLane P_Lane = JobLane::Worker);

    // Runs one job from the lane on the calling thread. Returns false if the
    // lane was empty.
    bool RunOne(JobLane P_Lane);

    // Runs jobs on the calling thread until none are scheduled or running. This
    // is for shutdown, tests and tools: a dependency between jobs should be a
    // continuation, not a wait.
    void WaitForIdle();

    // How a thread that is not a worker waits: it runs jobs from either lane until
    // the condition holds, and yields the processor while there are none. It
    // only sleeps once a wait has gone on for a good while, because a sleep is
    // rounded up to the timer tick, which is about 15 ms on Windows, and that
    // would be added to the wait.
    void HelpUntil(bool (*P_Done)(const void* P_Context), const void* P_Context);

    // Spawned tasks register while they exist, so Shutdown can tell whether any
    // is still suspended when everything else is done.
    void TaskStarted();
    void TaskFinished();
    uint32_t GetTaskCount() const;

    uint32_t GetWorkerCount() const;

    // Jobs that are queued or running.
    uint32_t GetPendingCount() const;

    static bool IsWorkerThread();

private:
    JobSystem();

    friend class JobWorker;

    struct Impl;

    void RunWorker();
    void Execute(const Job& P_Job);

    std::unique_ptr<Impl> M_Impl;
};
