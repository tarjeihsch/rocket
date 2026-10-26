#include "Jobs/JobCounter.h"

#include <span>

#include "Assertion.h"
#include "Jobs/JobResume.h"

namespace
{
    constexpr size_t Lane_Count = static_cast<size_t>(JobLane::Count);
    constexpr size_t Release_Batch_Size = 16;
}

// Not a real waiter, and never dereferenced.
JobCounter::Waiter* JobCounter::Done()
{
    return reinterpret_cast<Waiter*>(~uintptr_t(0));
}

JobCounter::JobCounter(const uint32_t P_Count)
    : M_Count(0)
    , M_Waiters(nullptr)
{
    Reset(P_Count);
}

JobCounter::~JobCounter()
{
    ensure(IsDone(), "JobCounter destroyed while work or waiters were outstanding");
}

void JobCounter::Add(const uint32_t P_Count)
{
    if (P_Count == 0)
    {
        return;
    }

    // Adding to a counter at zero reopens it.
    if (M_Waiters.load(std::memory_order_acquire) == Done())
    {
        M_Waiters.store(nullptr, std::memory_order_relaxed);
    }

    M_Count.fetch_add(P_Count, std::memory_order_relaxed);
}

void JobCounter::Signal(const uint32_t P_Count)
{
    if (P_Count == 0)
    {
        return;
    }

    const uint32_t Previous = M_Count.fetch_sub(P_Count, std::memory_order_acq_rel);

    ensure(Previous >= P_Count, "JobCounter signalled more often than it was added to");
    if (Previous < P_Count)
    {
        M_Count.fetch_add(P_Count, std::memory_order_relaxed);
        return;
    }

    if (Previous == P_Count)
    {
        Release();
    }
}

void JobCounter::Reset(const uint32_t P_Count)
{
    const Waiter* const Head = M_Waiters.load(std::memory_order_acquire);
    ensure(Head == nullptr || Head == Done(), "JobCounter reset while it had waiters");

    M_Count.store(P_Count, std::memory_order_relaxed);
    M_Waiters.store(P_Count == 0 ? Done() : nullptr, std::memory_order_release);
}

bool JobCounter::IsDone() const
{
    return M_Waiters.load(std::memory_order_acquire) == Done();
}

void JobCounter::Wait()
{
    const bool On_Worker = JobSystem::IsWorkerThread();
    ensure(!On_Worker, "JobCounter::Wait called from a worker");
    if (On_Worker)
    {
        return;
    }

    JobSystem::Get().HelpUntil([](const void* P_Counter)
    {
        return static_cast<const JobCounter*>(P_Counter)->IsDone();
    }, this);
}

bool JobCounter::TryPark(Waiter& P_Waiter)
{
    Waiter* Head = M_Waiters.load(std::memory_order_acquire);

    do
    {
        if (Head == Done())
        {
            return false;
        }

        P_Waiter.Next = Head;
    }
    while (!M_Waiters.compare_exchange_weak(Head, &P_Waiter, std::memory_order_acq_rel, std::memory_order_acquire));

    return true;
}

void JobCounter::Release()
{
    // Nothing below touches the counter again: once it is marked done, whoever
    // was waiting for it, or a coroutine resumed from the list, can destroy it.
    Waiter* Node = M_Waiters.exchange(Done(), std::memory_order_acq_rel);

    ensure(Node != Done(), "JobCounter released twice");
    if (Node == Done())
    {
        return;
    }

    JobSystem& Jobs = JobSystem::Get();

    Job    Batches[Lane_Count][Release_Batch_Size];
    size_t Fill[Lane_Count] = {};

    while (Node != nullptr)
    {
        // A waiter lives in its coroutine's frame, which is gone once it has
        // run, so everything needed is read before its batch is scheduled.
        Waiter* const Next = Node->Next;
        const JobLane Lane = Node->Lane;
        const size_t Lane_Index = static_cast<size_t>(Lane);

        Batches[Lane_Index][Fill[Lane_Index]++] = MakeResumeJob(Node->Handle);

        if (Fill[Lane_Index] == Release_Batch_Size)
        {
            Jobs.Schedule(std::span<const Job>(Batches[Lane_Index], Fill[Lane_Index]), Lane);
            Fill[Lane_Index] = 0;
        }

        Node = Next;
    }

    for (size_t Lane_Index = 0; Lane_Index < Lane_Count; ++Lane_Index)
    {
        if (Fill[Lane_Index] > 0)
        {
            Jobs.Schedule(std::span<const Job>(Batches[Lane_Index], Fill[Lane_Index]), static_cast<JobLane>(Lane_Index));
        }
    }
}
