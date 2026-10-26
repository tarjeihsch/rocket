#pragma once

#include <coroutine>

#include "Jobs/JobSystem.h"

// The job that resumes a suspended coroutine. Everything that parks a coroutine
// and later wakes it goes through here, so the scheduler only ever sees a Job.
inline Job MakeResumeJob(const std::coroutine_handle<> P_Handle)
{
    return Job
    {
        [](void* P_Data) { std::coroutine_handle<>::from_address(P_Data).resume(); },
        P_Handle.address()
    };
}
