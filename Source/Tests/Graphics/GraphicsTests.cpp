// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>

#include <GraphicsUtils.h>

static void TestDeferredReleases()
{
    DeferredReleaseQueue queue;
    std::vector<int> order;

    // The frames they are added in only go forward, as the frames do.
    queue.Add(1, [&]
    {
        order.push_back(1);
    });
    queue.Add(1, [&]
    {
        order.push_back(2);
    });
    queue.Add(2, [&]
    {
        order.push_back(3);
    });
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
        queue.Add(10, [&]
        {
            order.push_back(6);
        });
    });

    // What it frees moves into it, and goes as it runs.
    auto resource = std::make_unique<int>(4);
    queue.Add(5, [&order, resource = std::move(resource)]
    {
        order.push_back(*resource);
    });

    queue.RunUntil(4);
    assert((order == std::vector<int>{ 1, 2, 3, 5 }));
    assert(queue.GetCount() == 2);

    queue.RunUntil(9);
    assert((order == std::vector<int>{ 1, 2, 3, 5, 4 }));

    queue.RunAll();
    assert((order == std::vector<int>{ 1, 2, 3, 5, 4, 6 }));
    assert(queue.GetCount() == 0);
}

static void TestSlotAllocator()
{
    // Every second slot from 4, lowest first.
    SlotAllocator slots(4, 8, 2);
    assert(slots.GetFreeCount() == 4);
    assert(slots.Allocate() == 4);
    assert(slots.Allocate() == 6);
    assert(slots.Allocate() == 8);
    assert(slots.Allocate() == 10);
    assert(slots.Allocate() == InvalidResourceIndex);

    // A released slot is the next one handed out.
    slots.Release(6);
    assert(slots.GetFreeCount() == 1);
    assert(slots.Allocate() == 6);
    assert(slots.GetFreeCount() == 0);
}

int main()
{
    TestDeferredReleases();
    TestSlotAllocator();

    std::printf("All graphics tests passed\n");
    return 0;
}
