// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <atomic>
#include <coroutine>
#include <exception>
#include <thread>
#include <vector>

#include "Jobs/JobCounter.h"
#include "Jobs/JobSystem.h"

// The smallest coroutine that can be started and forgotten. The real task type
// comes later; this only gives the awaiter something to suspend.
struct Detached
{
    struct promise_type
    {
        Detached get_return_object() { return {}; }
        std::suspend_never initial_suspend() noexcept { return {}; }
        std::suspend_never final_suspend() noexcept { return {}; }
        void return_void() {}
        void unhandled_exception() { std::terminate(); }
    };
};

static void SignalJob(void* data)
{
    static_cast<JobCounter*>(data)->Signal();
}

struct Tally
{
    std::atomic<uint32_t> Resumed{0};
    std::atomic<uint32_t> OnWorker{0};
    std::atomic<uint32_t> OnMain{0};
};

static void Count(Tally& tally, std::thread::id main_id)
{
    tally.Resumed.fetch_add(1);

    if (JobSystem::IsWorkerThread())
    {
        tally.OnWorker.fetch_add(1);
    }

    if (std::this_thread::get_id() == main_id)
    {
        tally.OnMain.fetch_add(1);
    }
}

static Detached AwaitOnWorker(JobCounter& counter, Tally& tally, std::thread::id main_id)
{
    co_await counter;
    Count(tally, main_id);
}

static Detached AwaitOnMain(JobCounter& counter, Tally& tally, std::thread::id main_id)
{
    co_await counter.Await(JobLane::Main);
    Count(tally, main_id);
}

static void TestBlockingWait()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    // Starts out done, and stays done for a wait that has nothing to wait for.
    JobCounter empty;
    assert(empty.IsDone());
    empty.Wait();

    constexpr uint32_t job_count = 100000;
    JobCounter counter(job_count);
    assert(!counter.IsDone());

    std::vector<Job> batch(job_count, Job{ &SignalJob, &counter });
    jobs.Schedule(std::span<const Job>(batch));

    counter.Wait();
    assert(counter.IsDone());

    // The same counter can run another round once it is done.
    counter.Reset(3);
    assert(!counter.IsDone());

    for (int i = 0; i < 3; ++i)
    {
        jobs.Schedule(Job{ &SignalJob, &counter });
    }

    counter.Wait();
    assert(counter.IsDone());

    // Several signals at once count the same as one at a time.
    counter.Reset(10);
    counter.Signal(4);
    assert(!counter.IsDone());
    counter.Signal(0);
    assert(!counter.IsDone());
    counter.Signal(6);
    assert(counter.IsDone());

    // Add also reopens a done counter.
    counter.Add(2);
    assert(!counter.IsDone());
    counter.Signal();
    assert(!counter.IsDone());
    counter.Signal();
    assert(counter.IsDone());

    jobs.Shutdown();
}

// Whoever sees the counter done is free to destroy it, even though the final
// Signal may still be returning on another thread. A counter that is touched
// afterwards shows up here as a crash in a debug heap.
static void TestDestroyRightAfterWait()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    for (int i = 0; i < 5000; ++i)
    {
        JobCounter* counter = new JobCounter(2);

        jobs.Schedule(Job{ &SignalJob, counter });
        jobs.Schedule(Job{ &SignalJob, counter });

        counter->Wait();
        delete counter;
    }

    jobs.Shutdown();
}

static void TestCoroutineWaiters()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    const std::thread::id main_id = std::this_thread::get_id();

    // Waiters that arrive before, during and after the counter reaches zero.
    constexpr uint32_t waiter_count = 40;
    constexpr uint32_t job_count = 40;

    for (int round = 0; round < 500; ++round)
    {
        JobCounter counter(job_count);
        Tally tally;

        std::vector<Job> batch(job_count, Job{ &SignalJob, &counter });

        for (uint32_t i = 0; i < waiter_count / 2; ++i)
        {
            AwaitOnWorker(counter, tally, main_id);
        }

        jobs.Schedule(std::span<const Job>(batch));

        for (uint32_t i = 0; i < waiter_count / 2; ++i)
        {
            AwaitOnWorker(counter, tally, main_id);
        }

        jobs.WaitForIdle();
        assert(counter.IsDone());
        assert(tally.Resumed == waiter_count);

        // A waiter that parked was resumed by a worker. One that arrived after
        // the counter was done never suspended and ran right here.
        assert(tally.OnWorker + tally.OnMain == waiter_count);
    }

    // A counter that is already done does not suspend.
    JobCounter done;
    Tally tally;
    AwaitOnWorker(done, tally, main_id);
    assert(tally.Resumed == 1);
    assert(tally.OnMain == 1);

    jobs.Shutdown();
}

static void TestMainLaneWaiters()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(2);

    const std::thread::id main_id = std::this_thread::get_id();

    // More than one release batch, so the batching path is covered too.
    constexpr uint32_t waiter_count = 40;

    JobCounter counter(1);
    Tally tally;

    for (uint32_t i = 0; i < waiter_count; ++i)
    {
        AwaitOnMain(counter, tally, main_id);
    }

    assert(tally.Resumed == 0);

    jobs.Schedule(Job{ &SignalJob, &counter });

    // The waiters are Main jobs, so they run when this thread pumps the lane.
    jobs.WaitForIdle();

    assert(tally.Resumed == waiter_count);
    assert(tally.OnMain == waiter_count);
    assert(tally.OnWorker == 0);

    jobs.Shutdown();
}

int main()
{
    TestBlockingWait();
    TestDestroyRightAfterWait();
    TestCoroutineWaiters();
    TestMainLaneWaiters();

    return 0;
}
