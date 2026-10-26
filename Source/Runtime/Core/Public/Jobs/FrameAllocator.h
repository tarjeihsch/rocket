#pragma once

#include <cstddef>

// Memory for coroutine frames. A frame is a few hundred bytes that is allocated
// and freed once per task, so the heap would sit on the hot path of the job
// system. Blocks are grouped in size classes and each thread keeps a few of
// every class, which makes the common allocation and free a pointer swap with
// no lock. A thread that frees more than it allocates hands blocks to a shared
// list that other threads refill from, so a frame can be freed on any thread.
//
// Anything larger than the biggest class goes straight to the heap.
namespace JobFrames
{
    void* Allocate(size_t P_Size);

    // The size must be the one given to Allocate.
    void Free(void* P_Block, size_t P_Size);

    // Hands the calling thread's blocks to the shared lists. A thread that is
    // about to exit calls it so its blocks stay available to the others.
    void FlushThreadCache();

    // Gives the shared lists, and the calling thread's blocks, back to the heap.
    void Trim();
}
