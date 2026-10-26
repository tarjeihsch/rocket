// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "Jobs/FrameAllocator.h"

struct Allocation
{
    void*  Block;
    size_t Size;
    uint8_t Pattern;
};

static void Fill(const Allocation& allocation)
{
    std::memset(allocation.Block, allocation.Pattern, allocation.Size);
}

// A block that overlaps another, or is handed out twice, breaks its pattern.
static void CheckAndFree(const Allocation& allocation)
{
    const uint8_t* bytes = static_cast<const uint8_t*>(allocation.Block);

    for (size_t i = 0; i < allocation.Size; ++i)
    {
        assert(bytes[i] == allocation.Pattern);
    }

    JobFrames::Free(allocation.Block, allocation.Size);
}

static void TestSizesAndAlignment()
{
    std::vector<Allocation> live;

    // Every size up to past the biggest class, so both paths are covered.
    for (size_t size = 1; size <= 1200; size += 7)
    {
        void* block = JobFrames::Allocate(size);
        assert(block != nullptr);
        assert(reinterpret_cast<uintptr_t>(block) % alignof(std::max_align_t) == 0);

        Allocation allocation{ block, size, static_cast<uint8_t>(size) };
        Fill(allocation);
        live.push_back(allocation);
    }

    for (const Allocation& allocation : live)
    {
        CheckAndFree(allocation);
    }

    // A freed block of the same class is the next one handed out.
    void* first = JobFrames::Allocate(100);
    JobFrames::Free(first, 100);
    assert(JobFrames::Allocate(120) == first);
    JobFrames::Free(first, 120);

    JobFrames::Trim();
}

// One thread allocates and another frees, so blocks travel through the shared
// lists, and each thread also churns through its own.
static void TestAcrossThreads()
{
    std::mutex mutex;
    std::vector<Allocation> handoff;
    bool producing = true;

    std::thread producer([&]
    {
        for (uint32_t i = 0; i < 200000; ++i)
        {
            const size_t size = 16 + (i * 37) % 1100;
            void* block = JobFrames::Allocate(size);
            Allocation allocation{ block, size, static_cast<uint8_t>(i) };
            Fill(allocation);

            std::lock_guard<std::mutex> lock(mutex);
            handoff.push_back(allocation);
        }

        std::lock_guard<std::mutex> lock(mutex);
        producing = false;
    });

    auto consume = [&]
    {
        for (;;)
        {
            Allocation allocation{};
            bool done = false;

            {
                std::lock_guard<std::mutex> lock(mutex);

                if (!handoff.empty())
                {
                    allocation = handoff.back();
                    handoff.pop_back();
                }
                else
                {
                    done = !producing;
                }
            }

            if (allocation.Block != nullptr)
            {
                CheckAndFree(allocation);
            }
            else if (done)
            {
                break;
            }
            else
            {
                std::this_thread::yield();
            }
        }

        JobFrames::FlushThreadCache();
    };

    std::thread consumer_a(consume);
    std::thread consumer_b(consume);

    producer.join();
    consumer_a.join();
    consumer_b.join();

    assert(handoff.empty());
    JobFrames::Trim();
}

int main()
{
    TestSizesAndAlignment();
    TestAcrossThreads();

    return 0;
}
