#pragma once

#include <coroutine>
#include <exception>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

#include "Assertion.h"
#include "Jobs/FrameAllocator.h"
#include "Jobs/JobCounter.h"
#include "Jobs/JobResume.h"
#include "Jobs/JobSystem.h"

// A coroutine that produces a T. A task is lazy: nothing runs until it is
// started, in one of three ways.
//
//   co_await task      Runs it right here, on the awaiting thread, with no
//                      scheduling, and continues when it finishes. Chains of
//                      these use no more stack than a single call.
//   Spawn(task)        Hands it to a worker and forgets it.
//   RunBlocking(task)  For a thread that is not a worker: runs it as a job and
//                      waits for the result. See also WhenAll.
//
// Rules a coroutine has to follow, since it can resume on another thread:
//   - Take parameters by value. A reference is gone once the caller moves on.
//   - Do not hold a std::mutex, or rely on thread_local state, across a co_await.
//   - Do not make a capturing lambda a coroutine: its captures are destroyed
//     with the lambda, not with the frame. Pass them as parameters instead.
//   - Never block a worker. Wait with co_await.
//
// An exception that leaves a task is a bug, as everywhere else in the engine.
template<typename T = void>
class Task;

namespace JobDetail
{
    template<typename T>
    struct TaskResult
    {
        using Type = T;
    };

    // Lets a task that returns nothing take part where a value is expected.
    template<>
    struct TaskResult<void>
    {
        using Type = std::monostate;
    };

    // What every task does when it finishes, whatever it returns.
    class TaskPromiseBase
    {
    public:
        std::suspend_always initial_suspend() const noexcept
        {
            return {};
        }

        class FinalAwaiter
        {
        public:
            bool await_ready() const noexcept
            {
                return false;
            }

            template<typename Promise>
            std::coroutine_handle<> await_suspend(const std::coroutine_handle<Promise> P_Handle) const noexcept
            {
                return P_Handle.promise().Complete(P_Handle);
            }

            void await_resume() const noexcept
            {
            }
        };

        FinalAwaiter final_suspend() const noexcept
        {
            return {};
        }

        void unhandled_exception() const noexcept
        {
            ensure(false, "Unhandled exception in a task");
            std::terminate();
        }

        static void* operator new(const size_t P_Size)
        {
            return JobFrames::Allocate(P_Size);
        }

        static void operator delete(void* const P_Frame, const size_t P_Size)
        {
            JobFrames::Free(P_Frame, P_Size);
        }

        // Resume this coroutine when the task finishes.
        void SetContinuation(const std::coroutine_handle<> P_Continuation) noexcept
        {
            M_Continuation = P_Continuation;
        }

        // Signal this counter when the task finishes.
        void SetCounter(JobCounter* const P_Counter) noexcept
        {
            M_Counter = P_Counter;
        }

        // Destroy the frame when the task finishes. Spawn does this.
        void SetDetached() noexcept
        {
            M_Detached = true;
        }

    private:
        friend class FinalAwaiter;

        // Runs at the final suspend point and returns what to run next. Once a
        // counter is signalled or the frame destroyed, the frame may be gone, so
        // nothing in it is touched afterwards.
        std::coroutine_handle<> Complete(std::coroutine_handle<> P_Self) noexcept;

        std::coroutine_handle<> M_Continuation;
        JobCounter*             M_Counter = nullptr;
        bool                    M_Detached = false;
    };

    template<typename T>
    class TaskPromise : public TaskPromiseBase
    {
    public:
        Task<T> get_return_object() noexcept;

        template<typename U = T>
        void return_value(U&& P_Value)
        {
            M_Value.emplace(std::forward<U>(P_Value));
        }

        T TakeValue()
        {
            ensure(M_Value.has_value(), "Result taken from a task that has not finished");
            return std::move(*M_Value);
        }

    private:
        std::optional<T> M_Value;
    };

    template<>
    class TaskPromise<void> : public TaskPromiseBase
    {
    public:
        Task<void> get_return_object() noexcept;

        void return_void() const noexcept
        {
        }
    };
}

template<typename T>
class [[nodiscard]] Task
{
public:
    using promise_type = JobDetail::TaskPromise<T>;
    using Handle = std::coroutine_handle<promise_type>;
    using Result = typename JobDetail::TaskResult<T>::Type;

    Task() noexcept = default;

    explicit Task(const Handle P_Handle) noexcept
        : M_Handle(P_Handle)
    {
    }

    Task(Task&& P_Other) noexcept
        : M_Handle(std::exchange(P_Other.M_Handle, {}))
    {
    }

    Task& operator=(Task&& P_Other) noexcept
    {
        if (this != &P_Other)
        {
            Destroy();
            M_Handle = std::exchange(P_Other.M_Handle, {});
        }

        return *this;
    }

    Task(const Task&) = delete;
    Task& operator=(const Task&) = delete;

    ~Task()
    {
        Destroy();
    }

    bool IsValid() const noexcept
    {
        return static_cast<bool>(M_Handle);
    }

    bool IsDone() const noexcept
    {
        return M_Handle && M_Handle.done();
    }

    // Gives up the frame to whoever starts it next, who is then responsible for it.
    Handle Release() noexcept
    {
        return std::exchange(M_Handle, {});
    }

    Handle GetHandle() const noexcept
    {
        return M_Handle;
    }

    promise_type& GetPromise() const noexcept
    {
        return M_Handle.promise();
    }

    // The value of a finished task, or std::monostate if it returns nothing.
    Result TakeResult()
    {
        if constexpr (std::is_void_v<T>)
        {
            ensure(IsDone(), "Result taken from a task that has not finished");
            return Result{};
        }
        else
        {
            return M_Handle.promise().TakeValue();
        }
    }

    class Awaiter
    {
    public:
        explicit Awaiter(Task& P_Task) noexcept
            : M_Task(P_Task)
        {
        }

        bool await_ready() const noexcept
        {
            return false;
        }

        // Start the task on this thread by returning its handle, and have it
        // return to the awaiting coroutine the same way.
        std::coroutine_handle<> await_suspend(const std::coroutine_handle<> P_Awaiting) noexcept
        {
            ensure(M_Task.IsValid() && !M_Task.IsDone(), "co_await on a task that is empty or has already run");

            M_Task.GetPromise().SetContinuation(P_Awaiting);
            return M_Task.GetHandle();
        }

        T await_resume()
        {
            if constexpr (std::is_void_v<T>)
            {
                M_Task.TakeResult();
            }
            else
            {
                return M_Task.TakeResult();
            }
        }

    private:
        Task& M_Task;
    };

    Awaiter operator co_await() & noexcept
    {
        return Awaiter(*this);
    }

    // A task that is awaited as a temporary lives until the end of the
    // expression, which is after await_resume has taken the value.
    Awaiter operator co_await() && noexcept
    {
        return Awaiter(*this);
    }

private:
    void Destroy() noexcept
    {
        if (M_Handle)
        {
            M_Handle.destroy();
            M_Handle = nullptr;
        }
    }

    Handle M_Handle;
};

namespace JobDetail
{
    template<typename T>
    Task<T> TaskPromise<T>::get_return_object() noexcept
    {
        return Task<T>(std::coroutine_handle<TaskPromise<T>>::from_promise(*this));
    }

    inline Task<void> TaskPromise<void>::get_return_object() noexcept
    {
        return Task<void>(std::coroutine_handle<TaskPromise<void>>::from_promise(*this));
    }
}

// Starts a task on a worker, or whichever lane, and lets it go. The frame is
// destroyed when the task finishes, and a result is discarded. The system counts
// spawned tasks that have not finished, which is how Shutdown notices one that
// is still suspended.
template<typename T>
void Spawn(Task<T>&& P_Task, const JobLane P_Lane = JobLane::Worker)
{
    const typename Task<T>::Handle Handle = P_Task.Release();
    ensure(static_cast<bool>(Handle), "Spawn of an empty task");

    if (!Handle)
    {
        return;
    }

    Handle.promise().SetDetached();

    JobSystem& Jobs = JobSystem::Get();
    Jobs.TaskStarted();
    Jobs.Schedule(MakeResumeJob(Handle), P_Lane);
}

// Runs a task as a job and returns its result. The calling thread helps with
// other jobs while it waits. For a thread that is not a worker, such as the
// main thread: a task waits for another with co_await.
template<typename T>
T RunBlocking(Task<T>&& P_Task, const JobLane P_Lane = JobLane::Worker)
{
    Task<T> Owned = std::move(P_Task);
    ensure(Owned.IsValid(), "RunBlocking of an empty task");

    JobCounter Done(1);
    Owned.GetPromise().SetCounter(&Done);

    JobSystem::Get().Schedule(MakeResumeJob(Owned.GetHandle()), P_Lane);
    Done.Wait();

    return static_cast<T>(Owned.TakeResult());
}

// co_await JobHop(lane) continues the coroutine as a job on that lane, which is how
// a task moves to another thread: JobHop(JobLane::Main) to touch
// main-thread state, JobHop(JobLane::Worker) to leave it.
class JobHop
{
public:
    explicit JobHop(const JobLane P_Lane = JobLane::Worker) noexcept
        : M_Lane(P_Lane)
    {
    }

    bool await_ready() const noexcept
    {
        return false;
    }

    // The coroutine can be running on another thread, and this awaiter gone,
    // before Schedule returns, so nothing here is used afterwards.
    void await_suspend(const std::coroutine_handle<> P_Handle) const
    {
        JobSystem::Get().Schedule(MakeResumeJob(P_Handle), M_Lane);
    }

    void await_resume() const noexcept
    {
    }

private:
    JobLane M_Lane;
};

// co_await JobYield() puts the coroutine at the back of the worker queue, so a
// long task can give the jobs behind it a turn. It resumes on a worker, whichever
// thread it was on.
class JobYield : public JobHop
{
public:
    JobYield() noexcept
        : JobHop(JobLane::Worker)
    {
    }
};
