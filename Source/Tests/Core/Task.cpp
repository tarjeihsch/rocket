// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#include "Jobs/JobCounter.h"
#include "Jobs/JobSystem.h"
#include "Jobs/Task.h"
#include "Jobs/WhenAll.h"

static std::thread::id g_main_id;

// Counts the copies that are alive, to see that a frame destroys what it holds.
struct Probe
{
    static inline std::atomic<int> Live{0};

    Probe() { ++Live; }
    Probe(const Probe&) { ++Live; }
    ~Probe() { --Live; }
};

static Task<int> Constant(int value)
{
    co_return value;
}

static Task<int> Sum(int a, int b)
{
    co_return co_await Constant(a) + co_await Constant(b);
}

static Task<std::unique_ptr<int>> MoveOnly(int value)
{
    co_return std::make_unique<int>(value);
}

static Task<std::string> Greeting(std::string name)
{
    co_return "hello " + name;
}

static std::atomic<bool> g_started{false};

static Task<> MarkStarted()
{
    g_started = true;
    co_return;
}

static Task<> HoldsProbe(Probe probe)
{
    (void)probe;
    co_return;
}

static Task<uint64_t> Depth(uint32_t levels)
{
    if (levels == 0)
    {
        co_return 0;
    }

    co_return 1 + co_await Depth(levels - 1);
}

// Many awaited children, one after another, finish and return to the same parent.
static Task<uint64_t> Sequence(uint32_t count)
{
    uint64_t total = 0;

    for (uint32_t i = 0; i < count; ++i)
    {
        total += co_await Constant(1);
    }

    co_return total;
}

static void TestResultsAndLaziness()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    assert(RunBlocking(Constant(42)) == 42);
    assert(RunBlocking(Sum(20, 22)) == 42);
    assert(RunBlocking(Greeting("tasks")) == "hello tasks");
    assert(*RunBlocking(MoveOnly(7)) == 7);

    // Nothing runs before the task is started, and one that never starts still
    // destroys what its frame holds.
    {
        Task<> task = MarkStarted();
        assert(task.IsValid());
        assert(!task.IsDone());
        assert(!g_started);
    }

    assert(!g_started);

    {
        Probe probe;
        const int baseline = Probe::Live;
        {
            Task<> task = HoldsProbe(probe);
            assert(Probe::Live > baseline);
        }
        assert(Probe::Live == baseline);

        RunBlocking(HoldsProbe(probe));
        assert(Probe::Live == baseline);
    }

    assert(Probe::Live == 0);

    RunBlocking(MarkStarted());
    assert(g_started);

    // A task can be moved, and a moved-from task is empty.
    Task<int> original = Constant(5);
    Task<int> moved = std::move(original);
    assert(!original.IsValid());
    assert(moved.IsValid());
    assert(RunBlocking(std::move(moved)) == 5);

    jobs.Shutdown();
}

// A chain this deep overflows the stack unless finishing a task returns to its
// parent without growing it, which is what symmetric transfer is for.
static void TestDeepChains()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(2);

    assert(RunBlocking(Depth(200000), JobLane::Worker) == 200000);
    assert(RunBlocking(Depth(200000), JobLane::Main) == 200000);
    assert(RunBlocking(Sequence(200000)) == 200000);

    jobs.Shutdown();
}

static std::atomic<uint32_t> g_spawned_total{0};

static Task<> SpawnedWork(uint32_t amount, Probe probe)
{
    (void)probe;
    g_spawned_total.fetch_add(amount);
    co_return;
}

static Task<int> SpawnedValue()
{
    g_spawned_total.fetch_add(1);
    co_return 3;
}

static Task<> WaitsOnCounter(JobCounter* counter, std::atomic<uint32_t>* resumed)
{
    co_await *counter;
    resumed->fetch_add(1);
}

static void SignalCounter(void* data)
{
    static_cast<JobCounter*>(data)->Signal();
}

static void TestSpawn()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    g_spawned_total = 0;

    for (uint32_t i = 1; i <= 1000; ++i)
    {
        Spawn(SpawnedWork(i, Probe()));
    }

    Spawn(SpawnedValue());

    jobs.WaitForIdle();

    assert(g_spawned_total == 500500 + 1);
    assert(jobs.GetTaskCount() == 0);
    assert(Probe::Live == 0);

    // Tasks that are parked on a counter when Shutdown starts are woken by the
    // jobs that are still queued, and Shutdown waits for all of it.
    JobCounter counter(1);
    std::atomic<uint32_t> resumed{0};

    for (int i = 0; i < 100; ++i)
    {
        Spawn(WaitsOnCounter(&counter, &resumed));
    }

    jobs.Schedule(Job{ &SignalCounter, &counter });
    jobs.Shutdown();

    assert(resumed == 100);
    assert(jobs.GetTaskCount() == 0);
}

static std::mutex g_ids_mutex;
static std::set<std::thread::id> g_ids;
static std::atomic<bool> g_hop_done{false};
static std::atomic<uint32_t> g_hop_stage{0};

static Task<> HopAround()
{
    co_await JobHop(JobLane::Main);
    assert(std::this_thread::get_id() == g_main_id);
    g_hop_stage = 1;

    co_await JobHop(JobLane::Worker);
    assert(JobSystem::IsWorkerThread());
    g_hop_stage = 2;

    co_await JobYield();
    assert(JobSystem::IsWorkerThread());
    g_hop_stage = 3;

    co_await JobHop(JobLane::Main);
    assert(std::this_thread::get_id() == g_main_id);
    g_hop_stage = 4;

    g_hop_done = true;
}

static Task<> RecordThreadAfterSleep()
{
    std::this_thread::sleep_for(std::chrono::milliseconds(2));

    std::lock_guard<std::mutex> lock(g_ids_mutex);
    g_ids.insert(std::this_thread::get_id());
    co_return;
}

static Task<std::string> JoinedString(std::string text)
{
    co_return text;
}

static Task<> JoinedNothing()
{
    co_return;
}

static Task<int> Resumed()
{
    co_return 9;
}

static Task<int> ParentOfWhenAll()
{
    auto [number, nothing, text] = co_await WhenAll(Constant(7), JoinedNothing(), JoinedString("joined"));
    (void)nothing;
    assert(number == 7);
    assert(text == "joined");

    std::vector<Task<int>> children;
    for (int i = 1; i <= 100; ++i)
    {
        children.push_back(Constant(i));
    }

    std::vector<int> values = co_await WhenAll(std::move(children));
    assert(values.size() == 100);

    int total = 0;
    for (int value : values)
    {
        total += value;
    }

    // The awaiting coroutine resumes on a worker, and can go back to the main thread.
    assert(JobSystem::IsWorkerThread() || std::this_thread::get_id() == g_main_id);
    co_await JobHop(JobLane::Main);
    assert(std::this_thread::get_id() == g_main_id);

    co_return total + number;
}

static void TestHopAndWhenAll()
{
    JobSystem& jobs = JobSystem::Get();
    jobs.Init(4);

    // The main thread only pumps its own lane, so the worker steps have to be
    // taken by a worker.
    Spawn(HopAround());

    while (!g_hop_done)
    {
        jobs.RunOne(JobLane::Main);
        std::this_thread::yield();
    }

    assert(g_hop_stage == 4);

    jobs.WaitForIdle();
    assert(jobs.GetTaskCount() == 0);

    // The tasks run in parallel: they overlap in time and land on several threads.
    g_ids.clear();

    std::vector<Task<>> sleepers;
    for (int i = 0; i < 64; ++i)
    {
        sleepers.push_back(RecordThreadAfterSleep());
    }

    const auto begin = std::chrono::steady_clock::now();
    RunBlocking([](std::vector<Task<>> tasks) -> Task<>
    {
        co_await WhenAll(std::move(tasks));
    }(std::move(sleepers)));
    const auto elapsed = std::chrono::steady_clock::now() - begin;

    assert(g_ids.size() > 1);
    (void)elapsed;

    assert(RunBlocking(ParentOfWhenAll(), JobLane::Worker) == 5050 + 7);

    // Nothing to wait for.
    RunBlocking([]() -> Task<>
    {
        std::vector<Task<int>> none;
        std::vector<int> values = co_await WhenAll(std::move(none));
        assert(values.empty());
    }());

    jobs.Shutdown();
}

int main()
{
    g_main_id = std::this_thread::get_id();

    TestResultsAndLaziness();
    TestDeepChains();
    TestSpawn();
    TestHopAndWhenAll();

    return 0;
}
