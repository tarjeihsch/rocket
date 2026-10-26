#include "Jobs/Task.h"

std::coroutine_handle<> JobDetail::TaskPromiseBase::Complete(const std::coroutine_handle<> P_Self) noexcept
{
    if (M_Detached)
    {
        JobSystem::Get().TaskFinished();
        P_Self.destroy();
        return std::noop_coroutine();
    }

    if (M_Counter != nullptr)
    {
        // Whoever waits on the counter owns this frame once it is signalled, and
        // can destroy it on another thread at once.
        JobCounter* const Counter = M_Counter;
        Counter->Signal();
        return std::noop_coroutine();
    }

    return M_Continuation ? M_Continuation : std::noop_coroutine();
}
