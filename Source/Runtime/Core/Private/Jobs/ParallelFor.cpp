#include "Jobs/ParallelFor.h"

#include <algorithm>
#include <new>
#include <span>

#include "Jobs/FrameAllocator.h"
#include "Math/MathTypes.h"

namespace
{
    // With an automatic grain, how many chunks every thread that takes part gets
    // on average. More than one lets a thread that finishes early take over from
    // one that is slow.
    constexpr uint32_t Chunks_Per_Thread = 4;

    constexpr uint32_t Helper_Batch_Size = 32;
}

JobDetail::ParallelForState::ParallelForState(const Body P_Body, void* const P_Context, const uint32_t P_Count, const uint32_t P_Grain, const uint32_t P_Chunks) noexcept
    : M_Body(P_Body)
    , M_Context(P_Context)
    , M_Count(P_Count)
    , M_Grain(P_Grain)
    , M_Refs(1)
    , M_Counter(P_Chunks)
{
}

JobDetail::ParallelForState* JobDetail::ParallelForState::Start(const Body P_Body, void* const P_Context, const uint32_t P_Count, uint32_t P_Grain)
{
    if (P_Count == 0)
    {
        return nullptr;
    }

    JobSystem& Jobs = JobSystem::Get();
    const uint32_t Worker_Count = Jobs.GetWorkerCount();

    if (P_Grain == 0)
    {
        const uint64_t Target_Chunks = static_cast<uint64_t>(Worker_Count + 1) * Chunks_Per_Thread;
        P_Grain = static_cast<uint32_t>((std::max)(uint64_t(1), (P_Count + Target_Chunks - 1) / Target_Chunks));
    }

    // 64 bits, so that a count near the limit does not wrap on the way.
    const uint32_t Chunks = static_cast<uint32_t>((static_cast<uint64_t>(P_Count) + P_Grain - 1) / P_Grain);

    if (Chunks == 1)
    {
        P_Body(P_Context, 0, P_Count);
        return nullptr;
    }

    void* const Memory = JobFrames::Allocate(sizeof(ParallelForState));
    ParallelForState* const State = new (Memory) ParallelForState(P_Body, P_Context, P_Count, P_Grain, Chunks);

    // The caller is one of the threads, so a worker that calls this has one
    // fewer to ask. More helpers than chunks would only find nothing to do.
    const uint32_t Caller_Workers = JobSystem::IsWorkerThread() ? 1 : 0;
    const uint32_t Idle_Workers = Worker_Count > Caller_Workers ? Worker_Count - Caller_Workers : 0;
    const uint32_t Helper_Count = Math::Min(Chunks - 1, Idle_Workers);

    if (Helper_Count > 0)
    {
        // Each helper holds a reference, taken before any of them can let go of it.
        State->M_Refs.fetch_add(Helper_Count, std::memory_order_relaxed);

        Job Batch[Helper_Batch_Size];

        for (Job& Helper : Batch)
        {
            Helper = Job{ &HelperEntry, State };
        }

        for (uint32_t Scheduled = 0; Scheduled < Helper_Count; Scheduled += Helper_Batch_Size)
        {
            const uint32_t Batch_Count = Math::Min(Helper_Batch_Size, Helper_Count - Scheduled);
            Jobs.Schedule(std::span<const Job>(Batch, Batch_Count));
        }
    }

    State->Work();
    return State;
}

void JobDetail::ParallelForState::Release() noexcept
{
    if (M_Refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
    {
        this->~ParallelForState();
        JobFrames::Free(this, sizeof(ParallelForState));
    }
}

void JobDetail::ParallelForState::Work()
{
    uint32_t Finished = 0;

    for (;;)
    {
        const uint64_t Begin = M_Next.fetch_add(M_Grain, std::memory_order_relaxed);

        if (Begin >= M_Count)
        {
            break;
        }

        const uint64_t End = (std::min)(Begin + M_Grain, static_cast<uint64_t>(M_Count));

        M_Body(M_Context, static_cast<uint32_t>(Begin), static_cast<uint32_t>(End));
        ++Finished;
    }

    // One signal for everything this thread ran. Whoever signals the last chunk
    // resumes the coroutine that is waiting.
    M_Counter.Signal(Finished);
}

void JobDetail::ParallelForState::HelperEntry(void* const P_State)
{
    ParallelForState* const State = static_cast<ParallelForState*>(P_State);

    State->Work();
    State->Release();
}
