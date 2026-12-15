#include "Utils/BlockAllocator.h"

#include <algorithm>
#include <bit>

#include "Assertion.h"
#include "Math/MathTypes.h"

BlockAllocator::BlockAllocator(u64 capacity, u64 alignment)
    : alignment(alignment)
    , heads(static_cast<size_t>(FirstLevelCount) * SecondLevelCount, NoNode)
{
    ensure(alignment > 0 && (alignment & (alignment - 1)) == 0, "A block alignment of %llu is not a power of two", static_cast<unsigned long long>(alignment));

    Grow(capacity);
}

void BlockAllocator::GetClass(u64 units, u32& first_level, u32& second_level)
{
    // The sizes below the second level count each have a list of their own, and those above
    // are a power of two, split into as many steps.
    if (units < SecondLevelCount)
    {
        first_level = 0;
        second_level = static_cast<u32>(units);
        return;
    }

    const u32 top_bit = static_cast<u32>(std::bit_width(units)) - 1;

    first_level = top_bit - SecondLevelBits + 1;
    second_level = static_cast<u32>(units >> (top_bit - SecondLevelBits)) - SecondLevelCount;
}

u32 BlockAllocator::NewNode()
{
    if (!unused_nodes.empty())
    {
        const u32 node = unused_nodes.back();
        unused_nodes.pop_back();
        nodes[node] = Node();
        return node;
    }

    nodes.emplace_back();
    return static_cast<u32>(nodes.size() - 1);
}

void BlockAllocator::ReleaseNode(u32 node)
{
    nodes[node] = Node();
    unused_nodes.push_back(node);
}

void BlockAllocator::AddFree(u32 node)
{
    u32 first_level = 0;
    u32 second_level = 0;
    GetClass(nodes[node].size / alignment, first_level, second_level);

    u32& head = heads[static_cast<size_t>(first_level) * SecondLevelCount + second_level];

    nodes[node].free = true;
    nodes[node].previous_free = NoNode;
    nodes[node].next_free = head;

    if (head != NoNode)
    {
        nodes[head].previous_free = node;
    }

    head = node;
    first_level_bits |= 1ull << first_level;
    second_level_bits[first_level] |= 1u << second_level;
    ++free_place_count;
}

void BlockAllocator::RemoveFree(u32 node)
{
    u32 first_level = 0;
    u32 second_level = 0;
    GetClass(nodes[node].size / alignment, first_level, second_level);

    Node& place = nodes[node];

    if (place.previous_free != NoNode)
    {
        nodes[place.previous_free].next_free = place.next_free;
    }
    else
    {
        u32& head = heads[static_cast<size_t>(first_level) * SecondLevelCount + second_level];
        head = place.next_free;

        if (head == NoNode)
        {
            second_level_bits[first_level] &= ~(1u << second_level);

            if (second_level_bits[first_level] == 0)
            {
                first_level_bits &= ~(1ull << first_level);
            }
        }
    }

    if (place.next_free != NoNode)
    {
        nodes[place.next_free].previous_free = place.previous_free;
    }

    place.free = false;
    place.previous_free = NoNode;
    place.next_free = NoNode;
    --free_place_count;
}

u32 BlockAllocator::FindFree(u64 size) const
{
    const u64 units = size / alignment;

    // The size rounded up to the start of the next class, so that every place of the class
    // that is found holds it, whichever is first in its list.
    u64 rounded = units;

    if (units >= SecondLevelCount)
    {
        rounded += (1ull << (std::bit_width(units) - 1 - SecondLevelBits)) - 1;
    }

    u32 first_level = 0;
    u32 second_level = 0;
    GetClass(rounded, first_level, second_level);

    if (first_level < FirstLevelCount)
    {
        u32 second_map = second_level_bits[first_level] & (~0u << second_level);

        if (second_map == 0)
        {
            const u64 first_map = first_level + 1 < FirstLevelCount ? first_level_bits & (~0ull << (first_level + 1)) : 0;

            if (first_map != 0)
            {
                first_level = static_cast<u32>(std::countr_zero(first_map));
                second_map = second_level_bits[first_level];
            }
        }

        if (second_map != 0)
        {
            return heads[static_cast<size_t>(first_level) * SecondLevelCount + static_cast<u32>(std::countr_zero(second_map))];
        }
    }

    // The places of the class of the size itself, which are not all large enough, so they are
    // looked through. This is how a block as large as a free place, as the whole range, is
    // still found.
    GetClass(units, first_level, second_level);

    for (u32 node = heads[static_cast<size_t>(first_level) * SecondLevelCount + second_level]; node != NoNode; node = nodes[node].next_free)
    {
        if (nodes[node].size >= size)
        {
            return node;
        }
    }

    return NoNode;
}

bool BlockAllocator::Allocate(u64 size, Block& block)
{
    if (capacity == 0 || size > capacity)
    {
        return false;
    }

    const u64 block_size = Math::Max((size + alignment - 1) / alignment * alignment, alignment);
    const u32 node = FindFree(block_size);

    if (node == NoNode)
    {
        return false;
    }

    RemoveFree(node);

    // What the block does not take stays free, right after it.
    if (nodes[node].size > block_size)
    {
        // Taken before the place is read, as a new node may move the nodes.
        const u32 rest = NewNode();
        Node& place = nodes[node];
        Node& rest_place = nodes[rest];

        rest_place.offset = place.offset + block_size;
        rest_place.size = place.size - block_size;
        rest_place.previous_place = node;
        rest_place.next_place = place.next_place;

        if (place.next_place != NoNode)
        {
            nodes[place.next_place].previous_place = rest;
        }
        else
        {
            last_place = rest;
        }

        place.next_place = rest;
        place.size = block_size;
        AddFree(rest);
    }

    nodes[node].used = true;

    block.offset = nodes[node].offset;
    block.size = block_size;
    block.node = node;

    used_size += block_size;
    ++block_count;
    high_water_mark = Math::Max(high_water_mark, block.offset + block_size);
    return true;
}

void BlockAllocator::Free(const Block& block)
{
    const bool in_use = block.size > 0 && block.node < nodes.size() && nodes[block.node].used
        && nodes[block.node].offset == block.offset && nodes[block.node].size == block.size;

    ensure(in_use, "Freeing a block of %llu units at %llu that is not in use",
        static_cast<unsigned long long>(block.size), static_cast<unsigned long long>(block.offset));

    if (!in_use)
    {
        return;
    }

    used_size -= block.size;
    --block_count;

    u32 node = block.node;
    nodes[node].used = false;

    // It joins the free places on either side of it.
    const u32 next = nodes[node].next_place;

    if (next != NoNode && nodes[next].free)
    {
        RemoveFree(next);

        nodes[node].size += nodes[next].size;
        nodes[node].next_place = nodes[next].next_place;

        if (nodes[node].next_place != NoNode)
        {
            nodes[nodes[node].next_place].previous_place = node;
        }
        else
        {
            last_place = node;
        }

        ReleaseNode(next);
    }

    const u32 previous = nodes[node].previous_place;

    if (previous != NoNode && nodes[previous].free)
    {
        RemoveFree(previous);

        nodes[previous].size += nodes[node].size;
        nodes[previous].next_place = nodes[node].next_place;

        if (nodes[previous].next_place != NoNode)
        {
            nodes[nodes[previous].next_place].previous_place = previous;
        }
        else
        {
            last_place = previous;
        }

        ReleaseNode(node);
        node = previous;
    }

    AddFree(node);
}

void BlockAllocator::Grow(u64 new_capacity)
{
    const u64 aligned = new_capacity / alignment * alignment;

    if (aligned <= capacity)
    {
        return;
    }

    // An allocator made with no capacity has no lists yet.
    if (heads.empty())
    {
        heads.assign(static_cast<size_t>(FirstLevelCount) * SecondLevelCount, NoNode);
    }

    const u64 added = aligned - capacity;

    if (last_place != NoNode && nodes[last_place].free)
    {
        // Its size, and so its list, changes.
        RemoveFree(last_place);
        nodes[last_place].size += added;
        AddFree(last_place);
    }
    else
    {
        const u32 node = NewNode();
        nodes[node].offset = capacity;
        nodes[node].size = added;
        nodes[node].previous_place = last_place;

        if (last_place != NoNode)
        {
            nodes[last_place].next_place = node;
        }

        last_place = node;
        AddFree(node);
    }

    capacity = aligned;
}
