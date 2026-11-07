// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <chrono>
#include <cstdio>
#include <map>
#include <random>
#include <vector>

#include "Utils/BlockAllocator.h"

// Checks the blocks in use against each other: each starts at a multiple of the alignment, lies
// in the range, and overlaps no other, and the allocator counts them and their units as they are.
static void CheckBlocks(const BlockAllocator& allocator, const std::vector<BlockAllocator::Block>& blocks)
{
    std::map<u64, u64> by_offset;
    u64 used = 0;

    for (const BlockAllocator::Block& block : blocks)
    {
        assert(block.IsValid());
        assert(block.offset % allocator.GetAlignment() == 0);
        assert(block.size % allocator.GetAlignment() == 0);
        assert(block.offset + block.size <= allocator.GetCapacity());
        assert(by_offset.emplace(block.offset, block.size).second);
        used += block.size;
    }

    u64 end = 0;

    for (const auto& [offset, size] : by_offset)
    {
        assert(offset >= end);
        end = offset + size;
    }

    assert(allocator.GetUsedSize() == used);
    assert(allocator.GetBlockCount() == blocks.size());
}

static void TestBasics()
{
    BlockAllocator allocator(1024, 16);
    BlockAllocator::Block a;
    BlockAllocator::Block b;

    assert(allocator.GetCapacity() == 1024);
    assert(allocator.GetFreePlaceCount() == 1);

    // Sizes are rounded up to the alignment, and none is smaller than it.
    assert(allocator.Allocate(1, a));
    assert(a.offset == 0 && a.size == 16);

    assert(allocator.Allocate(100, b));
    assert(b.offset == 16 && b.size == 112);
    assert(allocator.GetUsedSize() == 128);
    assert(allocator.GetHighWaterMark() == 128);

    // Freed blocks join each other and the rest of the range again.
    allocator.Free(a);
    assert(allocator.GetFreePlaceCount() == 2);

    allocator.Free(b);
    assert(allocator.GetFreePlaceCount() == 1);
    assert(allocator.GetUsedSize() == 0);
    assert(allocator.GetBlockCount() == 0);

    // The capacity is rounded down to the alignment.
    const BlockAllocator rounded(1000, 16);
    assert(rounded.GetCapacity() == 992);
}

static void TestWholeRange()
{
    BlockAllocator allocator(4096, 64);
    BlockAllocator::Block whole;
    BlockAllocator::Block more;

    // A block as large as the free place, which the class rounding alone would not find.
    assert(allocator.Allocate(4096, whole));
    assert(whole.offset == 0 && whole.size == 4096);
    assert(!allocator.Allocate(1, more));
    assert(allocator.GetFreePlaceCount() == 0);

    allocator.Free(whole);
    assert(allocator.Allocate(4096, whole));
    allocator.Free(whole);

    // Larger than the range, which leaves the block as it was.
    more.offset = 7;
    assert(!allocator.Allocate(4097, more));
    assert(more.offset == 7);
}

static void TestGaps()
{
    BlockAllocator allocator(64 * 256, 256);
    std::vector<BlockAllocator::Block> blocks(64);

    for (BlockAllocator::Block& block : blocks)
    {
        assert(allocator.Allocate(256, block));
    }

    // Every other block freed leaves gaps of one block, which a block of one fits in and one of
    // two does not.
    for (size_t index = 0; index < blocks.size(); index += 2)
    {
        allocator.Free(blocks[index]);
    }

    assert(allocator.GetFreePlaceCount() == 32);

    BlockAllocator::Block block;
    assert(!allocator.Allocate(512, block));
    assert(allocator.Allocate(256, block));
    assert(block.offset % 512 == 0);
    allocator.Free(block);

    // Freeing the rest joins every gap into one place.
    for (size_t index = 1; index < blocks.size(); index += 2)
    {
        allocator.Free(blocks[index]);
    }

    assert(allocator.GetFreePlaceCount() == 1);
    assert(allocator.Allocate(64 * 256, block));
}

static void TestGrow()
{
    // An allocator made with nothing, which grows into a range.
    BlockAllocator empty;
    BlockAllocator::Block block;
    assert(!empty.Allocate(1, block));

    empty.Grow(64);
    assert(empty.Allocate(64, block));
    empty.Free(block);

    BlockAllocator allocator(100, 4);
    BlockAllocator::Block first;
    BlockAllocator::Block second;

    // A full range grows by a free place of its own after the last block.
    assert(allocator.Allocate(100, first));
    allocator.Grow(200);
    assert(allocator.GetCapacity() == 200);
    assert(allocator.GetFreePlaceCount() == 1);
    assert(allocator.Allocate(100, second));
    assert(second.offset == 100);

    // A range that ends in a free place makes that place longer, and a smaller capacity is
    // ignored.
    allocator.Free(second);
    allocator.Grow(300);
    allocator.Grow(50);
    assert(allocator.GetCapacity() == 300);
    assert(allocator.GetFreePlaceCount() == 1);
    assert(allocator.Allocate(200, second));
    assert(second.offset == 100);

    allocator.Free(first);
    allocator.Free(second);
    assert(allocator.GetFreePlaceCount() == 1);
    assert(allocator.Allocate(300, first));
}

static void TestRandom()
{
    std::mt19937 random(4242);
    BlockAllocator allocator(1 << 24, 16);
    std::vector<BlockAllocator::Block> blocks;

    // Sizes from tiny to a large share of the range, mostly small, so that the lists of every
    // class are used and the range is cut up and joined again and again.
    for (u32 step = 0; step < 200000; ++step)
    {
        const bool allocate = blocks.empty() || random() % 100 < 55;

        if (allocate)
        {
            const u64 size = random() % 8 == 0 ? random() % (1 << 20) + 1 : random() % 4096 + 1;
            BlockAllocator::Block block;

            if (allocator.Allocate(size, block))
            {
                assert(block.size >= size && block.size < size + 16);
                blocks.push_back(block);
            }
        }
        else
        {
            const size_t index = random() % blocks.size();
            allocator.Free(blocks[index]);
            blocks[index] = blocks.back();
            blocks.pop_back();
        }

        if (step % 20000 == 0)
        {
            CheckBlocks(allocator, blocks);
        }
    }

    CheckBlocks(allocator, blocks);

    for (const BlockAllocator::Block& block : blocks)
    {
        allocator.Free(block);
    }

    assert(allocator.GetUsedSize() == 0);
    assert(allocator.GetFreePlaceCount() == 1);

    BlockAllocator::Block whole;
    assert(allocator.Allocate(1 << 24, whole));
}

static void MeasureSpeed()
{
    std::mt19937 random(77);
    BlockAllocator allocator(1ull << 30, 16);
    std::vector<BlockAllocator::Block> blocks(4096);

    for (BlockAllocator::Block& block : blocks)
    {
        assert(allocator.Allocate(random() % 65536 + 1, block));
    }

    // Each step frees a block at random and allocates one of another size in its place.
    constexpr u32 Steps = 1000000;
    const auto start = std::chrono::steady_clock::now();

    for (u32 step = 0; step < Steps; ++step)
    {
        BlockAllocator::Block& block = blocks[random() % blocks.size()];
        allocator.Free(block);
        assert(allocator.Allocate(random() % 65536 + 1, block));
    }

    const double ns = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / Steps;

    std::printf("A free and an allocation of %u blocks take %.0f ns, with %u free places\n",
        static_cast<u32>(blocks.size()), ns, allocator.GetFreePlaceCount());
}

int main()
{
    TestBasics();
    TestWholeRange();
    TestGaps();
    TestGrow();
    TestRandom();
    MeasureSpeed();

    std::printf("All block allocator tests passed\n");
    return 0;
}
