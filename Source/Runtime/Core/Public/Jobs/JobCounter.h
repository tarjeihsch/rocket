#pragma once

#include <atomic>
#include <coroutine>
#include <cstdint>

#include "Jobs/JobSystem.h"

// Counts outstanding work and lets something wait for it to reach zero. A job
// that finishes calls Signal. Waiting is either blocking, from a thread that is
// not a worker, or `co_await counter` from a coroutine, which parks it until
// the last Signal and then resumes it as a job.
//
// The counter is done when it has reached zero and the last Signal has finished
// with it, so it is safe to destroy as soon as IsDone or Wait says so.
//
// Add the whole count before any of the work is scheduled. A counter that is
// signalled down to zero is done: it does not wait for an Add that comes later.
// Reset starts a done counter over.
class JobCounter
{
    struct Waiter
    {
        std::coroutine_handle<> Handle;
        Waiter*                 Next = nullptr;
        JobLane                 Lane = JobLane::Worker;
    };

public:
    // The waiter lives in the awaiter, which lives in the coroutine's frame, so
    // parking never allocates.
    class Awaiter
    {
    public:
        Awaiter(JobCounter& P_Counter, const JobLane P_Lane) noexcept
            : M_Counter(P_Counter)
        {
            M_Waiter.Lane = P_Lane;
        }

        bool await_ready() const noexcept
        {
            return M_Counter.IsDone();
        }

        // Returning false resumes the coroutine right here: the counter finished
        // between await_ready and now.
        bool await_suspend(const std::coroutine_handle<> P_Handle) noexcept
        {
            M_Waiter.Handle = P_Handle;
            return M_Counter.TryPark(M_Waiter);
        }

        void await_resume() const noexcept
        {
        }

    private:
        JobCounter& M_Counter;
        Waiter      M_Waiter;
    };

    explicit JobCounter(uint32_t P_Count = 0);
    ~JobCounter();

    JobCounter(const JobCounter&) = delete;
    JobCounter& operator=(const JobCounter&) = delete;

    void Add(uint32_t P_Count);

    // The last signal schedules every parked coroutine as one batch. Signalling
    // several at once is the same as signalling one at a time, with one atomic
    // operation.
    void Signal(uint32_t P_Count = 1);

    // Starts a done counter over. Nothing may be waiting on it.
    void Reset(uint32_t P_Count);

    bool IsDone() const;

    // Runs jobs on the calling thread until the counter is done. Not for workers,
    // which would be waiting on their own queue: a job waits with co_await.
    void Wait();

    // The coroutine resumes on a worker.
    Awaiter operator co_await() noexcept
    {
        return Awaiter(*this, JobLane::Worker);
    }

    // For a coroutine that has to continue on a particular lane, such as Main.
    Awaiter Await(const JobLane P_Lane) noexcept
    {
        return Awaiter(*this, P_Lane);
    }

private:
    static Waiter* Done();

    // Returns false if the counter finished first and the waiter was not parked.
    bool TryPark(Waiter& P_Waiter);

    void Release();

    std::atomic<uint32_t> M_Count;

    // The parked waiters, newest first, or a marker for done. Done is only set
    // once the final Signal has no more use for the counter.
    std::atomic<Waiter*>  M_Waiters;
};
