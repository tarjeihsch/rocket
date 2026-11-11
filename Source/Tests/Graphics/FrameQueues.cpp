// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include "FrameQueues.h"

// The queues only keep the buffers they are given, and never call them, so any address does.
static RHI::GPUBuffer* MakeBuffer(uintptr_t address)
{
    return reinterpret_cast<RHI::GPUBuffer*>(address);
}

static void TestDeferredReleases()
{
    DeferredReleaseQueue queue;
    std::vector<int> order;

    // The frames they are added in only go forward, as the frames do.
    queue.Add(1, [&] { order.push_back(1); });
    queue.Add(1, [&] { order.push_back(2); });
    queue.Add(2, [&] { order.push_back(3); });
    assert(queue.GetCount() == 3);

    queue.RunUntil(0);
    assert(order.empty());

    // Those of the frame and before it, in the order they were added.
    queue.RunUntil(1);
    assert((order == std::vector<int>{ 1, 2 }));

    // A release that adds another, which waits for its own frame.
    queue.Add(3, [&]
    {
        order.push_back(5);
        queue.Add(10, [&] { order.push_back(6); });
    });

    // What it frees moves into it, and goes as it runs.
    auto resource = std::make_unique<int>(4);
    queue.Add(5, [&order, resource = std::move(resource)] { order.push_back(*resource); });

    queue.RunUntil(4);
    assert((order == std::vector<int>{ 1, 2, 3, 5 }));
    assert(queue.GetCount() == 2);

    queue.RunUntil(9);
    assert((order == std::vector<int>{ 1, 2, 3, 5, 4 }));

    queue.RunAll();
    assert((order == std::vector<int>{ 1, 2, 3, 5, 4, 6 }));
    assert(queue.GetCount() == 0);
}

static std::vector<u8> MakeBytes(size_t size, u8 first)
{
    std::vector<u8> bytes(size);

    for (size_t index = 0; index < size; ++index)
    {
        bytes[index] = static_cast<u8>(first + index);
    }

    return bytes;
}

static void TestBufferUploads()
{
    BufferUploadQueue queue;
    RHI::GPUBuffer* a = MakeBuffer(0x1000);
    RHI::GPUBuffer* b = MakeBuffer(0x2000);

    std::vector<u8> source = MakeBytes(100, 0);
    const u64 a1 = queue.Queue(a, 0, source);
    const u64 a2 = queue.Queue(a, 500, MakeBytes(50, 7));
    const u64 b1 = queue.Queue(b, 64, MakeBytes(30, 9));
    const u64 a3 = queue.Queue(a, 1000, MakeBytes(200, 3));

    assert(a1 != 0 && a1 < a2 && a2 < b1 && b1 < a3);
    assert(queue.GetCount() == 4);
    assert(queue.GetQueuedBytes() == 380);

    // The bytes are its own, so the source can change meanwhile.
    source[0] = 99;

    // The oldest of the buffer while they fit, and none of another buffer.
    std::vector<BufferUploadQueue::Upload> taken;
    assert(queue.Take(a, 160, taken) == 150);
    assert(taken.size() == 2);
    assert(taken[0].id == a1 && taken[0].offset == 0 && taken[0].bytes == MakeBytes(100, 0));
    assert(taken[1].id == a2 && taken[1].offset == 500 && taken[1].buffer == a);
    assert(queue.GetQueuedBytes() == 230);

    // The next is larger than the budget, so it waits, and nothing after it goes first.
    taken.clear();
    assert(queue.Take(a, 100, taken) == 0);
    assert(taken.empty());

    // A copy that was taken cannot be cancelled, and one that waits can, once.
    assert(!queue.Cancel(a1));
    assert(queue.Cancel(a3));
    assert(!queue.Cancel(a3));
    assert(queue.Take(a, 1000, taken) == 0);

    assert(queue.Take(b, 30, taken) == 30);
    assert(taken.size() == 1 && taken[0].id == b1);
    assert(queue.GetCount() == 0);
    assert(queue.GetQueuedBytes() == 0);

    // A copy cancelled from the middle leaves those around it in their order.
    const u64 x1 = queue.Queue(a, 0, MakeBytes(10, 0));
    const u64 x2 = queue.Queue(a, 10, MakeBytes(10, 0));
    const u64 x3 = queue.Queue(a, 20, MakeBytes(10, 0));
    assert(queue.Cancel(x2));

    taken.clear();
    assert(queue.Take(a, 1000, taken) == 20);
    assert(taken.size() == 2 && taken[0].id == x1 && taken[1].id == x3);

    // A copy of no bytes is taken like any other.
    const u64 empty = queue.Queue(b, 0, {});
    taken.clear();
    assert(queue.Take(b, 0, taken) == 0);
    assert(taken.size() == 1 && taken[0].id == empty);

    // A buffer that goes takes its copies with it.
    queue.Queue(a, 0, MakeBytes(10, 0));
    queue.Queue(a, 0, MakeBytes(10, 0));
    const u64 kept = queue.Queue(b, 0, MakeBytes(10, 0));
    queue.CancelAll(a);
    assert(queue.GetCount() == 1);
    assert(queue.GetQueuedBytes() == 10);
    assert(queue.Cancel(kept));

    // A buffer moved into another takes its copies along, which keep their ids, their offsets and
    // their order among the copies already queued into the other one.
    const u64 m1 = queue.Queue(a, 0, MakeBytes(10, 0));
    const u64 m2 = queue.Queue(b, 10, MakeBytes(10, 0));
    const u64 m3 = queue.Queue(a, 20, MakeBytes(10, 0));
    queue.Move(a, b);

    taken.clear();
    assert(queue.Take(a, 1000, taken) == 0);
    assert(queue.Take(b, 1000, taken) == 30);
    assert(taken.size() == 3 && taken[0].id == m1 && taken[1].id == m2 && taken[2].id == m3);
    assert(taken[0].buffer == b && taken[0].offset == 0 && taken[2].buffer == b && taken[2].offset == 20);
    assert(queue.GetCount() == 0 && queue.GetQueuedBytes() == 0);

    // A moved copy can still be cancelled by its id.
    const u64 moved = queue.Queue(a, 0, MakeBytes(10, 0));
    queue.Move(a, b);
    assert(queue.Cancel(moved));
    assert(queue.GetCount() == 0 && queue.GetQueuedBytes() == 0);
}

int main()
{
    TestDeferredReleases();
    TestBufferUploads();

    std::printf("All frame queue tests passed\n");
    return 0;
}
