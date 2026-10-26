#pragma once

#include <coroutine>
#include <tuple>
#include <vector>

#include "Jobs/JobCounter.h"
#include "Jobs/JobResume.h"
#include "Jobs/JobSystem.h"
#include "Jobs/Task.h"

// Runs tasks in parallel and waits for all of them.
//
//   auto [Mesh, Texture] = co_await WhenAll(LoadMesh(Path), LoadTexture(Path));
//   std::vector<int> Values = co_await WhenAll(std::move(Tasks));
//
// Every task runs as a job on the Worker lane, and the awaiting coroutine
// resumes on a worker, wherever it was. A coroutine that needs to be on the main
// thread again follows up with co_await JobHop(JobLane::Main).
//
// The tuple holds one result per task, with std::monostate for a task that
// returns nothing. The vector form returns a std::vector<T>, or nothing when T
// is void. The tasks must be rvalues: they belong to the WhenAll from then on.

namespace JobDetail
{
    // Parks the awaiting coroutine on a counter that each task signals when it
    // finishes. The derived awaiters start the tasks.
    class WhenAllBase
    {
    public:
        WhenAllBase(const WhenAllBase&) = delete;
        WhenAllBase& operator=(const WhenAllBase&) = delete;

    protected:
        explicit WhenAllBase(const uint32_t P_Count)
            : M_Counter(P_Count)
            , M_Wait(M_Counter.Await(JobLane::Worker))
        {
        }

        bool IsReady() const noexcept
        {
            return M_Counter.IsDone();
        }

        // The waiter has to be parked before any task is scheduled: the last one
        // to finish resumes the coroutine, possibly on another thread, and that
        // can destroy this awaiter while the starting thread is still in it.
        bool Park(const std::coroutine_handle<> P_Awaiting) noexcept
        {
            return M_Wait.await_suspend(P_Awaiting);
        }

        JobCounter* GetCounter() noexcept
        {
            return &M_Counter;
        }

    private:
        JobCounter           M_Counter;
        JobCounter::Awaiter  M_Wait;
    };

    template<typename T>
    class WhenAllRange : public WhenAllBase
    {
    public:
        explicit WhenAllRange(std::vector<Task<T>>&& P_Tasks)
            : WhenAllBase(static_cast<uint32_t>(P_Tasks.size()))
            , M_Tasks(std::move(P_Tasks))
        {
        }

        bool await_ready() const noexcept
        {
            return IsReady();
        }

        bool await_suspend(const std::coroutine_handle<> P_Awaiting)
        {
            std::vector<Job> Jobs;
            Jobs.reserve(M_Tasks.size());

            for (Task<T>& Child : M_Tasks)
            {
                ensure(Child.IsValid(), "WhenAll of an empty task");
                Child.GetPromise().SetCounter(GetCounter());
                Jobs.push_back(MakeResumeJob(Child.GetHandle()));
            }

            if (!Park(P_Awaiting))
            {
                return false;
            }

            // Nothing of this awaiter may be used from here on.
            JobSystem::Get().Schedule(std::span<const Job>(Jobs));
            return true;
        }

        auto await_resume()
        {
            if constexpr (std::is_void_v<T>)
            {
                for (Task<T>& Child : M_Tasks)
                {
                    Child.TakeResult();
                }
            }
            else
            {
                std::vector<T> Results;
                Results.reserve(M_Tasks.size());

                for (Task<T>& Child : M_Tasks)
                {
                    Results.push_back(Child.TakeResult());
                }

                return Results;
            }
        }

    private:
        std::vector<Task<T>> M_Tasks;
    };

    template<typename... Ts>
    class WhenAllTuple : public WhenAllBase
    {
    public:
        explicit WhenAllTuple(Task<Ts>&&... P_Tasks)
            : WhenAllBase(static_cast<uint32_t>(sizeof...(Ts)))
            , M_Tasks(std::move(P_Tasks)...)
        {
        }

        bool await_ready() const noexcept
        {
            return IsReady();
        }

        bool await_suspend(const std::coroutine_handle<> P_Awaiting)
        {
            Job Jobs[sizeof...(Ts)];
            size_t Index = 0;

            auto Prepare = [&](auto& Child)
            {
                ensure(Child.IsValid(), "WhenAll of an empty task");
                Child.GetPromise().SetCounter(GetCounter());
                Jobs[Index++] = MakeResumeJob(Child.GetHandle());
            };

            std::apply([&](auto&... Child) { (Prepare(Child), ...); }, M_Tasks);

            if (!Park(P_Awaiting))
            {
                return false;
            }

            // Nothing of this awaiter may be used from here on.
            JobSystem::Get().Schedule(std::span<const Job>(Jobs));
            return true;
        }

        std::tuple<typename Task<Ts>::Result...> await_resume()
        {
            return std::apply([](auto&... Child)
            {
                return std::tuple<typename Task<Ts>::Result...>(Child.TakeResult()...);
            }, M_Tasks);
        }

    private:
        std::tuple<Task<Ts>...> M_Tasks;
    };
}

template<typename T0, typename... Ts>
[[nodiscard]] JobDetail::WhenAllTuple<T0, Ts...> WhenAll(Task<T0>&& P_First, Task<Ts>&&... P_Rest)
{
    return JobDetail::WhenAllTuple<T0, Ts...>(std::move(P_First), std::move(P_Rest)...);
}

template<typename T>
[[nodiscard]] JobDetail::WhenAllRange<T> WhenAll(std::vector<Task<T>>&& P_Tasks)
{
    return JobDetail::WhenAllRange<T>(std::move(P_Tasks));
}
