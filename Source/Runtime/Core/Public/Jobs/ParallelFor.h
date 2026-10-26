#pragma once

#include <atomic>
#include <coroutine>
#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

#include "Jobs/JobCounter.h"
#include "Jobs/JobSystem.h"

// Runs a function over the indices [0, Count) on several threads.
//
//   co_await ParallelFor(Count, Grain, [&](uint32_t Index) { ... });
//   co_await ParallelFor(Count, Grain, [&](uint32_t Begin, uint32_t End) { ... });
//   ParallelForBlocking(Count, Grain, Body);
//
// The indices are handed out in chunks of Grain. A Grain of 0, or leaving it
// out, picks about four chunks for every thread that takes part. The body that
// takes a range is called once per chunk and is the faster form for small work
// per index.
//
// The calling thread takes part, so the loop finishes even when every worker is
// busy, and helpers are only started for a loop of more than one chunk. A loop
// of one chunk runs on the spot.
//
// The body runs on several threads at once and must not block. It is used by
// reference, so it has to outlive the co_await, which a lambda written in the
// co_await expression does. Writes made by the body are visible after the wait.
//
// The coroutine continues on the thread that called ParallelFor when it did not
// have to wait for anyone. When it did, it resumes as a job on the given lane,
// which is the Worker lane unless told otherwise. Pass JobLane::Main from the
// main thread to get the same thread either way.
//
// ParallelForBlocking is for a thread that is not a worker, and helps with other
// jobs while it waits.

namespace JobDetail
{
    // Shared by the caller and its helper jobs. A helper can still be waiting in
    // the queue after the loop is done, and finds nothing to do when it gets its
    // turn, so the state lives until the last of them lets go of it. The loop
    // itself is finished as soon as the last chunk is.
    class ParallelForState
    {
    public:
        using Body = void (*)(void* P_Context, uint32_t P_Begin, uint32_t P_End);

        // Schedules the helpers and runs the caller's share of the chunks. Returns
        // null if the loop was already finished, because it had nothing to do or
        // was a single chunk. Otherwise the caller owns one reference, which it
        // gives back with Release, and the loop is done when the counter is.
        static ParallelForState* Start(Body P_Body, void* P_Context, uint32_t P_Count, uint32_t P_Grain);

        void Release() noexcept;

        JobCounter& GetCounter() noexcept
        {
            return M_Counter;
        }

    private:
        ParallelForState(Body P_Body, void* P_Context, uint32_t P_Count, uint32_t P_Grain, uint32_t P_Chunks) noexcept;

        // Claims and runs chunks until there are none left.
        void Work();

        static void HelperEntry(void* P_State);

        // The index of the next chunk to hand out, which every thread writes for
        // each chunk. The fields read after each claim sit next to it so that they
        // arrive with the same cache line.
        std::atomic<uint64_t>   M_Next{0};
        Body                    M_Body;
        void*                   M_Context;
        uint32_t                M_Count;
        uint32_t                M_Grain;

        std::atomic<uint32_t>   M_Refs;
        JobCounter              M_Counter;
    };

    template<typename Fn>
    void ParallelForInvoke(void* const P_Context, const uint32_t P_Begin, const uint32_t P_End)
    {
        Fn& Body = *static_cast<Fn*>(P_Context);

        if constexpr (std::is_invocable_v<Fn&, uint32_t, uint32_t>)
        {
            Body(P_Begin, P_End);
        }
        else
        {
            static_assert(std::is_invocable_v<Fn&, uint32_t>, "A ParallelFor body takes an index, or a begin and an end");

            for (uint32_t Index = P_Begin; Index < P_End; ++Index)
            {
                Body(Index);
            }
        }
    }

    template<typename Fn>
    void* ParallelForContext(Fn& P_Body) noexcept
    {
        // Fn can be const, but the body is only ever called through Fn&.
        return const_cast<void*>(static_cast<const void*>(std::addressof(P_Body)));
    }

    template<typename Fn>
    class ParallelForAwaiter
    {
    public:
        ParallelForAwaiter(const uint32_t P_Count, const uint32_t P_Grain, Fn& P_Body, const JobLane P_Lane) noexcept
            : M_Body(P_Body)
            , M_Count(P_Count)
            , M_Grain(P_Grain)
            , M_Lane(P_Lane)
        {
        }

        ~ParallelForAwaiter()
        {
            if (M_State != nullptr)
            {
                M_State->Release();
            }
        }

        ParallelForAwaiter(const ParallelForAwaiter&) = delete;
        ParallelForAwaiter& operator=(const ParallelForAwaiter&) = delete;

        // The caller's share of the work happens here, before the coroutine
        // suspends. A loop it finishes on its own never suspends at all.
        bool await_ready()
        {
            M_State = ParallelForState::Start(&ParallelForInvoke<Fn>, ParallelForContext(M_Body), M_Count, M_Grain);

            if (M_State == nullptr || M_State->GetCounter().IsDone())
            {
                return true;
            }

            M_Wait.emplace(M_State->GetCounter().Await(M_Lane));
            return false;
        }

        bool await_suspend(const std::coroutine_handle<> P_Awaiting) noexcept
        {
            return M_Wait->await_suspend(P_Awaiting);
        }

        void await_resume() const noexcept
        {
        }

    private:
        Fn&                                 M_Body;
        uint32_t                            M_Count;
        uint32_t                            M_Grain;
        JobLane                             M_Lane;
        ParallelForState*                   M_State = nullptr;
        std::optional<JobCounter::Awaiter>  M_Wait;
    };
}

template<typename Fn>
[[nodiscard]] JobDetail::ParallelForAwaiter<std::remove_reference_t<Fn>> ParallelFor(const uint32_t P_Count, const uint32_t P_Grain, Fn&& P_Body, const JobLane P_Lane = JobLane::Worker)
{
    return JobDetail::ParallelForAwaiter<std::remove_reference_t<Fn>>(P_Count, P_Grain, P_Body, P_Lane);
}

template<typename Fn>
[[nodiscard]] JobDetail::ParallelForAwaiter<std::remove_reference_t<Fn>> ParallelFor(const uint32_t P_Count, Fn&& P_Body, const JobLane P_Lane = JobLane::Worker)
{
    return JobDetail::ParallelForAwaiter<std::remove_reference_t<Fn>>(P_Count, 0, P_Body, P_Lane);
}

template<typename Fn>
void ParallelForBlocking(const uint32_t P_Count, const uint32_t P_Grain, Fn&& P_Body)
{
    using Body = std::remove_reference_t<Fn>;

    JobDetail::ParallelForState* const State = JobDetail::ParallelForState::Start(
        &JobDetail::ParallelForInvoke<Body>, JobDetail::ParallelForContext(P_Body), P_Count, P_Grain);

    if (State != nullptr)
    {
        State->GetCounter().Wait();
        State->Release();
    }
}

template<typename Fn>
void ParallelForBlocking(const uint32_t P_Count, Fn&& P_Body)
{
    ParallelForBlocking(P_Count, 0, std::forward<Fn>(P_Body));
}
