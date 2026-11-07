#pragma once

#include <vector>

#include "CoreTypes.h"

// Hands out blocks of a range of units, such as the bytes of a GPU buffer or the vertices of a
// pool, without touching the range itself: what it knows of each place is kept on the side.
//
// It is a two-level segregated fit (TLSF) allocator. The free places are kept in lists by their
// size class, a power of two split into 32 steps, with a bit for each list that has a place, so
// that the smallest class sure to fit is found with two bit scans. Allocating and freeing take
// the same short time however many blocks there are. A block that is freed joins the free places
// on either side of it at once, so the range never breaks up into free places that touch.
//
// A request is rounded up to the alignment, and every block starts at a multiple of it.
class BlockAllocator
{
public:
    // A block of the range. An empty one is no block. The node is the allocator's own record of
    // it, which Free reads back.
    struct Block
    {
        u64 offset = 0;
        u64 size = 0;
        u32 node = 0;

        bool IsValid() const { return size > 0; }
    };

    BlockAllocator() = default;

    // A range of capacity units, whose blocks start at multiples of the alignment, a power of
    // two. The capacity is rounded down to the alignment.
    explicit BlockAllocator(u64 capacity, u64 alignment = 1);

    // A block of at least size units, or false when no free place is large enough, which leaves
    // the block as it was.
    bool Allocate(u64 size, Block& block);

    // Gives the block back. Freeing a block that is not in use, or twice, is caught and ignored.
    void Free(const Block& block);

    // Makes the range longer, up to new_capacity units, rounded down to the alignment. The new
    // units join the free place at the end, when there is one.
    void Grow(u64 new_capacity);

    u64 GetCapacity() const { return capacity; }
    u64 GetAlignment() const { return alignment; }

    // The units in blocks, and the most the range has been used up to, from its start.
    u64 GetUsedSize() const { return used_size; }
    u64 GetHighWaterMark() const { return high_water_mark; }

    u32 GetBlockCount() const { return block_count; }
    u32 GetFreePlaceCount() const { return free_place_count; }

private:
    static constexpr u32 SecondLevelBits = 5;
    static constexpr u32 SecondLevelCount = 1u << SecondLevelBits;
    static constexpr u32 FirstLevelCount = 64;
    static constexpr u32 NoNode = 0xFFFFFFFFu;

    // A place of the range, free or in a block, with the places just before and after it in the
    // range, and when it is free, the places before and after it in its list.
    struct Node
    {
        u64 offset = 0;
        u64 size = 0;
        u32 previous_place = NoNode;
        u32 next_place = NoNode;
        u32 previous_free = NoNode;
        u32 next_free = NoNode;
        bool free = false;
        bool used = false;
    };

    // The list a free place of the size, in units of the alignment, is in.
    static void GetClass(u64 units, u32& first_level, u32& second_level);

    u32 NewNode();
    void ReleaseNode(u32 node);

    void AddFree(u32 node);
    void RemoveFree(u32 node);

    // A free place that holds at least size units, or NoNode.
    u32 FindFree(u64 size) const;

    u64 capacity = 0;
    u64 alignment = 1;

    std::vector<Node> nodes;
    std::vector<u32> unused_nodes;

    // The place at the end of the range, which Grow makes longer when it is free.
    u32 last_place = NoNode;

    // The first free place of each list, and which lists have one.
    std::vector<u32> heads;
    u64 first_level_bits = 0;
    u32 second_level_bits[FirstLevelCount] = {};

    u64 used_size = 0;
    u64 high_water_mark = 0;
    u32 block_count = 0;
    u32 free_place_count = 0;
};
