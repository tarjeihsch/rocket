#include "Jobs/FrameAllocator.h"

#include <cstdint>
#include <mutex>
#include <new>

namespace
{
    constexpr size_t Granularity = 64;
    constexpr size_t Max_Size = 1024;
    constexpr size_t Class_Count = Max_Size / Granularity;

    // Blocks of one class a thread keeps before it hands some to the shared list.
    constexpr uint32_t Local_Limit = 64;

    // Blocks moved between a thread and the shared list at a time.
    constexpr uint32_t Batch_Size = 32;

    struct Block
    {
        Block* Next;
    };

    struct Bin
    {
        Block*   Head;
        uint32_t Count;
    };

    // A frame can be freed at any point in a thread's life, including its last,
    // so the cache is a plain array that needs no destructor.
    thread_local Bin T_Bins[Class_Count];

    struct SharedBins
    {
        std::mutex Mutex;
        Bin        Bins[Class_Count];
    };

    SharedBins G_Shared;

    size_t ClassIndex(const size_t P_Size)
    {
        return P_Size == 0 ? 0 : (P_Size - 1) / Granularity;
    }

    size_t ClassSize(const size_t P_Index)
    {
        return (P_Index + 1) * Granularity;
    }

    // Moves the first Batch_Size blocks of the local bin to the shared bin.
    void Spill(Bin& P_Local, const size_t P_Index)
    {
        Block* const Head = P_Local.Head;
        Block* Tail = Head;

        for (uint32_t Index = 1; Index < Batch_Size; ++Index)
        {
            Tail = Tail->Next;
        }

        P_Local.Head = Tail->Next;
        P_Local.Count -= Batch_Size;

        std::lock_guard<std::mutex> Lock(G_Shared.Mutex);
        Bin& Shared = G_Shared.Bins[P_Index];

        Tail->Next = Shared.Head;
        Shared.Head = Head;
        Shared.Count += Batch_Size;
    }
}

void* JobFrames::Allocate(const size_t P_Size)
{
    if (P_Size > Max_Size)
    {
        return ::operator new(P_Size);
    }

    const size_t Index = ClassIndex(P_Size);
    Bin& Local = T_Bins[Index];

    if (Local.Head == nullptr)
    {
        std::lock_guard<std::mutex> Lock(G_Shared.Mutex);
        Bin& Shared = G_Shared.Bins[Index];

        while (Local.Count < Batch_Size && Shared.Head != nullptr)
        {
            Block* const Taken = Shared.Head;
            Shared.Head = Taken->Next;
            --Shared.Count;

            Taken->Next = Local.Head;
            Local.Head = Taken;
            ++Local.Count;
        }
    }

    if (Local.Head == nullptr)
    {
        return ::operator new(ClassSize(Index));
    }

    Block* const Taken = Local.Head;
    Local.Head = Taken->Next;
    --Local.Count;

    return Taken;
}

void JobFrames::Free(void* const P_Block, const size_t P_Size)
{
    if (P_Block == nullptr)
    {
        return;
    }

    if (P_Size > Max_Size)
    {
        ::operator delete(P_Block);
        return;
    }

    const size_t Index = ClassIndex(P_Size);
    Bin& Local = T_Bins[Index];

    Block* const Freed = static_cast<Block*>(P_Block);
    Freed->Next = Local.Head;
    Local.Head = Freed;

    if (++Local.Count > Local_Limit)
    {
        Spill(Local, Index);
    }
}

void JobFrames::FlushThreadCache()
{
    std::lock_guard<std::mutex> Lock(G_Shared.Mutex);

    for (size_t Index = 0; Index < Class_Count; ++Index)
    {
        Bin& Local = T_Bins[Index];

        if (Local.Head == nullptr)
        {
            continue;
        }

        Block* Tail = Local.Head;

        while (Tail->Next != nullptr)
        {
            Tail = Tail->Next;
        }

        Bin& Shared = G_Shared.Bins[Index];

        Tail->Next = Shared.Head;
        Shared.Head = Local.Head;
        Shared.Count += Local.Count;

        Local = {};
    }
}

void JobFrames::Trim()
{
    FlushThreadCache();

    std::lock_guard<std::mutex> Lock(G_Shared.Mutex);

    for (Bin& Shared : G_Shared.Bins)
    {
        while (Shared.Head != nullptr)
        {
            Block* const Next = Shared.Head->Next;
            ::operator delete(Shared.Head);
            Shared.Head = Next;
        }

        Shared.Count = 0;
    }
}
