#pragma once

#include <cstdint>
#include <thread>
#include <atomic>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "Math/MathTypes.h"

// Names the calling thread, as a debugger and a profiler show it.
void SetCurrentThreadName(const char* name);

enum class ThreadState
{
    Stopped,
    Starting,
    Running,
    Stopping
};

class Thread
{
public:
    explicit Thread(const uint32_t P_Id, const std::string& P_Name = "Thread")
        : M_Id(P_Id)
        , M_Name(P_Name)
        , M_State(ThreadState::Stopped)
    {
    }

    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;

    void Start()
    {
        if (M_State.load(std::memory_order_relaxed) != ThreadState::Stopped)
        {
            return;
        }

        M_State.store(ThreadState::Starting, std::memory_order_release);
        M_Thread = std::thread([this]
        {
            SetCurrentThreadName(M_Name.c_str());

            M_State.store(ThreadState::Running, std::memory_order_release);
            OnStart();
            Run();
            OnStop();
            M_State.store(ThreadState::Stopped, std::memory_order_release);
        });
    }

    void Stop()
    {
        while (M_State.load(std::memory_order_acquire) == ThreadState::Starting)
        {
            std::this_thread::yield();
        }

        // A plain store here could overwrite Stopped if Run returns right now.
        ThreadState Expected = ThreadState::Running;
        M_State.compare_exchange_strong(Expected, ThreadState::Stopping, std::memory_order_acq_rel);

        // A thread whose Run returned on its own is Stopped already, but it still
        // has to be joined before it is destroyed.
        if (M_Thread.joinable())
        {
            M_Thread.join();
        }
    }

    inline const uint32_t GetId() const
    {
        return M_Id;
    }

    inline const char* GetName() const
    {
        return M_Name.c_str();
    }

    inline bool IsRunning() const 
    {
        return M_State.load(std::memory_order_acquire) == ThreadState::Running;
    }

protected:
    virtual void Run() = 0;
    
    virtual void OnStart() {};
    virtual void OnStop() {};

private:
    const uint32_t              M_Id;
    std::string                 M_Name;
    std::atomic<ThreadState>    M_State;
    std::thread                 M_Thread;
};

template<typename Thread_T>
class ThreadPool
{
    static_assert(std::is_base_of_v<Thread, Thread_T>, "T must derive from Thread class");

public:
    // Any extra arguments are passed to every Thread_T after its index.
    template<typename... Args>
    explicit ThreadPool(const uint32_t P_Thread_Count, Args&&... P_Args)
    {
        Resize(P_Thread_Count, P_Args...);
    }

    ~ThreadPool()
    {
        Shrink(0);
    }

    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    // The count is capped at the number of hardware threads. The arguments are
    // passed as lvalues because every new thread gets the same ones.
    template<typename... Args>
    void Resize(const uint32_t P_Thread_Count, Args&&... P_Args)
    {
        // hardware_concurrency is allowed to report 0 when it cannot tell.
        const uint32_t Max_Thread_Count = Math::Max(1u, std::thread::hardware_concurrency());
        const uint32_t New_Thread_Count = Math::Min(P_Thread_Count, Max_Thread_Count);
        const uint32_t Current_Thread_Count = Size();

        if (New_Thread_Count < Current_Thread_Count)
        {
            Shrink(New_Thread_Count);
        }
        else
        {
            M_Thread_Data.reserve(New_Thread_Count);

            for (uint32_t Index = Current_Thread_Count; Index < New_Thread_Count; ++Index)
            {
                std::unique_ptr<Thread_T>& New_Thread = M_Thread_Data.emplace_back(std::make_unique<Thread_T>(Index, P_Args...));
                New_Thread->Start();
            }
        }
    }

    inline uint32_t Size() const
    {
        return static_cast<uint32_t>(M_Thread_Data.size());
    }

    inline Thread_T& operator[](const uint32_t P_Index) const
    {
        return *M_Thread_Data[P_Index];
    }

private:
    // Kept apart from Resize so that shutting down never needs to construct a thread.
    void Shrink(const uint32_t P_Thread_Count)
    {
        for (uint32_t Index = P_Thread_Count; Index < Size(); ++Index)
        {
            M_Thread_Data[Index]->Stop();
        }

        M_Thread_Data.resize(P_Thread_Count);
    }

    std::vector<std::unique_ptr<Thread_T>> M_Thread_Data;
};
