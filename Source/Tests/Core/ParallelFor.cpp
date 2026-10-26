// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "Jobs/JobSystem.h"
#include "Jobs/ParallelFor.h"
#include "Jobs/Task.h"

static std::thread::id g_main_id;

// Every index has to be visited exactly once, by a range that fits the grain.
struct Marks
{
    explicit Marks(uint32_t count) : Hits(count) {}

    void Mark(uint32_t begin, uint32_t end, uint32_t grain)
    {
        assert(begin < end);
        assert(end <= Hits.size());
        assert(grain == 0 || end - begin <= grain);

        for (uint32_t i = begin; i < end; ++i)
        {
            Hits[i].fetch_add(1);
        }
    }

    void ExpectOnce() const
    {
        for (const std::atomic<uint8_t>& hit : Hits)
        {
            assert(hit.load() == 1);
        }
    }

    void ExpectNever() const
    {
        for (const std::atomic<uint8_t>& hit : Hits)
        {
            assert(hit.load() == 0);
        }
    }

    std::vector<std::atomic<uint8_t>> Hits;
};

static void TestCoverage()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    // Per index and per range, with a grain that does and does not divide the count.
    for (const auto [count, grain] : { std::pair<uint32_t, uint32_t>{ 1000000, 1000 },
                                       { 1000003, 977 },
                                       { 10, 1 },
                                       { 7, 3 },
                                       { 2, 1 },
                                       { 100000, 0 },
                                       { 99, 0 } })
    {
        Marks per_index(count);
        ParallelForBlocking(count, grain, [&](uint32_t index) { per_index.Mark(index, index + 1, 0); });
        per_index.ExpectOnce();

        Marks per_range(count);
        ParallelForBlocking(count, grain, [&](uint32_t begin, uint32_t end) { per_range.Mark(begin, end, grain); });
        per_range.ExpectOnce();
    }

    // Nothing to do never calls the body.
    Marks untouched(4);
    ParallelForBlocking(0, 1, [&](uint32_t index) { untouched.Mark(index, index + 1, 0); });
    ParallelForBlocking(0, [&](uint32_t index) { untouched.Mark(index, index + 1, 0); });
    untouched.ExpectNever();

    // A single chunk runs right here, without involving a worker.
    std::atomic<uint32_t> calls{0};
    ParallelForBlocking(50, 50, [&](uint32_t begin, uint32_t end)
    {
        assert(begin == 0 && end == 50);
        assert(std::this_thread::get_id() == g_main_id);
        calls.fetch_add(1);
    });
    ParallelForBlocking(50, 1000, [&](uint32_t begin, uint32_t end)
    {
        assert(begin == 0 && end == 50);
        calls.fetch_add(1);
    });
    ParallelForBlocking(1, [&](uint32_t index)
    {
        assert(index == 0);
        calls.fetch_add(1);
    });
    assert(calls == 3);

    // Writes made by the body are visible once the loop returns, with no atomics.
    std::vector<uint64_t> values(500000);
    ParallelForBlocking(static_cast<uint32_t>(values.size()), 256, [&](uint32_t index) { values[index] = uint64_t(index) * 3 + 1; });
    for (uint32_t i = 0; i < values.size(); ++i)
    {
        assert(values[i] == uint64_t(i) * 3 + 1);
    }

    jobs.Shutdown();
}

// The ranges near the top of the 32-bit range must not wrap.
static void TestLargeCounts()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    std::mutex mutex;
    std::vector<std::pair<uint32_t, uint32_t>> ranges;

    ParallelForBlocking(0xFFFFFFFFu, 0x80000000u, [&](uint32_t begin, uint32_t end)
    {
        std::lock_guard<std::mutex> lock(mutex);
        ranges.emplace_back(begin, end);
    });

    std::sort(ranges.begin(), ranges.end());
    assert(ranges.size() == 2);
    assert(ranges[0] == std::make_pair(0u, 0x80000000u));
    assert(ranges[1] == std::make_pair(0x80000000u, 0xFFFFFFFFu));

    // The automatic grain, over a count that cannot be walked index by index.
    std::atomic<uint64_t> covered{0};
    std::atomic<uint64_t> chunks{0};

    ParallelForBlocking(0xFFFFFFFFu, [&](uint32_t begin, uint32_t end)
    {
        covered.fetch_add(end - begin);
        chunks.fetch_add(1);
    });

    assert(covered == 0xFFFFFFFFull);
    assert(chunks > 1);

    jobs.Shutdown();
}

static Task<uint64_t> SumOfSquares(std::vector<uint64_t>* data, uint32_t grain, JobLane lane)
{
    co_await ParallelFor(static_cast<uint32_t>(data->size()), grain, [data](uint32_t index)
    {
        (*data)[index] = uint64_t(index) * index;
    }, lane);

    uint64_t sum = 0;
    for (uint64_t value : *data)
    {
        sum += value;
    }

    co_return sum;
}

// Whether the loop was finished by the caller alone or the coroutine had to
// wait for the others, a coroutine that asked for the Main lane is on it.
static Task<> StaysOnMain(uint32_t rounds)
{
    for (uint32_t round = 0; round < rounds; ++round)
    {
        // Work per chunk that is long enough for the helpers to still be busy
        // when the caller runs out of chunks, some of the time.
        const uint32_t count = 8 + round % 57;
        std::atomic<uint32_t> done{0};

        co_await ParallelFor(count, 1 + round % 3, [&](uint32_t)
        {
            const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(round % 40);
            while (std::chrono::steady_clock::now() < until)
            {
            }

            done.fetch_add(1);
        }, JobLane::Main);

        assert(done == count);
        assert(std::this_thread::get_id() == g_main_id);
    }
}

static std::atomic<uint32_t> g_task_failures{0};

static Task<> LoopInSpawnedTask(uint32_t seed)
{
    std::vector<uint64_t> data(20000);

    co_await ParallelFor(static_cast<uint32_t>(data.size()), 0, [&data, seed](uint32_t index)
    {
        data[index] = uint64_t(index) ^ seed;
    });

    for (uint32_t i = 0; i < data.size(); ++i)
    {
        if (data[i] != (uint64_t(i) ^ seed))
        {
            g_task_failures.fetch_add(1);
        }
    }
}

static void TestInCoroutines()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    std::vector<uint64_t> data(300000);
    uint64_t expected = 0;
    for (uint64_t i = 0; i < data.size(); ++i)
    {
        expected += i * i;
    }

    assert(RunBlocking(SumOfSquares(&data, 128, JobLane::Worker)) == expected);

    // Waiting for the result of a loop that ends in a task that is on the main thread.
    assert(RunBlocking(SumOfSquares(&data, 0, JobLane::Main), JobLane::Main) == expected);

    RunBlocking(StaysOnMain(2000), JobLane::Main);

    // Many loops in flight together, each with its own helpers.
    g_task_failures = 0;
    for (uint32_t i = 0; i < 64; ++i)
    {
        Spawn(LoopInSpawnedTask(i + 1));
    }

    jobs.WaitForIdle();
    assert(g_task_failures == 0);
    assert(jobs.GetTaskCount() == 0);

    jobs.Shutdown();
}

static std::atomic<bool> g_release{false};
static std::atomic<uint32_t> g_occupied{0};

static void OccupyWorker(void*)
{
    g_occupied.fetch_add(1);

    while (!g_release)
    {
        std::this_thread::yield();
    }
}

// The helpers are queued behind jobs that do not finish, so the caller has to
// get through every chunk by itself, and must not wait for the helpers to run.
static void TestBusyWorkers()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(2);

    g_release = false;
    g_occupied = 0;

    jobs.Schedule(Job{ &OccupyWorker, nullptr });
    jobs.Schedule(Job{ &OccupyWorker, nullptr });

    while (g_occupied < 2)
    {
        std::this_thread::yield();
    }

    Marks marks(5000);
    ParallelForBlocking(5000, 10, [&](uint32_t begin, uint32_t end) { marks.Mark(begin, end, 10); });
    marks.ExpectOnce();

    // The helpers are still queued, and run harmlessly once the workers are free.
    assert(jobs.GetPendingCount() > 2);

    g_release = true;
    jobs.WaitForIdle();
    assert(jobs.GetPendingCount() == 0);

    jobs.Shutdown();
}

// The loop is finished long before its helpers get to run, over and over, so a
// helper that outlives the loop is exercised constantly.
static void TestLateHelpers()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    for (uint32_t round = 0; round < 5000; ++round)
    {
        const uint32_t count = 2 + round % 200;
        Marks marks(count);

        ParallelForBlocking(count, 1 + round % 4, [&](uint32_t begin, uint32_t end) { marks.Mark(begin, end, 0); });
        marks.ExpectOnce();
    }

    jobs.WaitForIdle();
    assert(jobs.GetPendingCount() == 0);

    jobs.Shutdown();
}

int main()
{
    g_main_id = std::this_thread::get_id();

    TestCoverage();
    TestLargeCounts();
    TestInCoroutines();
    TestBusyWorkers();
    TestLateHelpers();

    return 0;
}
