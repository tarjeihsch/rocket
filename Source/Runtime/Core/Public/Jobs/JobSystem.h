#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "Delegate.h"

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
    // Run by any worker thread.
    Worker, 
    Main,   // Run by whoever calls RunOne for it, normally the application loop.
    Count
};

class JobSystem
{
public:
    static JobSystem& Get();

    ~JobSystem();

    JobSystem(const JobSystem&) = delete;
    JobSystem& operator=(const JobSystem&) = delete;

    void Init(uint32_t P_Worker_Count = 0);
    void Shutdown();

    void Schedule(const Job& P_Job, JobLane P_Lane = JobLane::Worker);
    void Schedule(std::span<const Job> P_Jobs, JobLane P_Lane = JobLane::Worker);
    bool RunOne(JobLane P_Lane);
    void WaitForIdle();
    void HelpUntil(bool (*P_Done)(const void* P_Context), const void* P_Context);

    // Broadcast on the main thread when HelpUntil runs out of queued jobs, so systems
    // whose asynchronous completions live outside the job queues (such as GPU uploads)
    // can submit and retire pending work during blocking waits.
    MulticastDelegate<void()>& OnWait();

    void TaskStarted();
    void TaskFinished();
    uint32_t GetTaskCount() const;
    uint32_t GetWorkerCount() const;
    uint32_t GetPendingCount() const;

    static bool IsWorkerThread();

private:
    JobSystem();

    friend class JobWorker;

    void RunWorker();
    void Execute(const Job& P_Job);

    std::unique_ptr<struct Context> M_Context;
};
