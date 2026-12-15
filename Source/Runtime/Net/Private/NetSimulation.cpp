#include "NetSimulation.h"

#include <algorithm>
#include <cstring>

bool Net::Simulation::Later(const Due& a, const Due& b)
{
    return a.time != b.time ? a.time > b.time : a.order > b.order;
}

Net::Simulation::Simulation(u64 seed)
    : state(seed)
{
}

float Net::Simulation::NextFloat()
{
    state += 0x9e3779b97f4a7c15ull;
    u64 z = state;
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    z = z ^ (z >> 31);

    return static_cast<float>(z >> 40) * (1.0f / 16777216.0f);
}

bool Net::Simulation::Hold(const NetAddress& to, std::span<const u8> bytes, double time)
{
    if (slots.empty())
    {
        slots.resize(Capacity);
        free_slots.reserve(Capacity);
        queue.reserve(Capacity);

        for (u32 slot = Capacity; slot > 0; --slot)
        {
            free_slots.push_back(slot - 1);
        }
    }

    if (free_slots.empty() || bytes.size() > NET_MAX_DATAGRAM_BYTES)
    {
        ++overflowed;
        return true;
    }

    const u32 slot = free_slots.back();
    free_slots.pop_back();

    Held& held = slots[slot];
    held.to = to;
    held.size = static_cast<u32>(bytes.size());
    std::memcpy(held.bytes, bytes.data(), bytes.size());

    queue.push_back({ time, order++, slot });
    std::push_heap(queue.begin(), queue.end(), Later);

    return true;
}

bool Net::Simulation::Send(const NetDatagramIO& io, const NetAddress& to, std::span<const u8> bytes, double now, const NetSimulationSettings& settings)
{
    if (!settings.IsActive())
    {
        return io.send(io.user, to, bytes);
    }

    const u32 copies = settings.duplicate > 0.0f && NextFloat() < settings.duplicate ? 2 : 1;
    bool sent = true;

    for (u32 copy = 0; copy < copies; ++copy)
    {
        if (settings.loss > 0.0f && NextFloat() < settings.loss)
        {
            ++lost;
            continue;
        }

        double delay = settings.latency_ms;

        if (settings.jitter_ms > 0.0f)
        {
            delay += settings.jitter_ms * (2.0 * NextFloat() - 1.0);
        }

        if (delay <= 0.0)
        {
            sent = io.send(io.user, to, bytes) && sent;
        }
        else
        {
            Hold(to, bytes, now + delay * 0.001);
        }
    }

    return sent;
}

void Net::Simulation::Flush(const NetDatagramIO& io, double now)
{
    while (!queue.empty() && queue.front().time <= now)
    {
        std::pop_heap(queue.begin(), queue.end(), Later);
        const u32 slot = queue.back().slot;
        queue.pop_back();

        const Held& held = slots[slot];
        io.send(io.user, held.to, std::span<const u8>(held.bytes, held.size));
        free_slots.push_back(slot);
    }
}

void Net::Simulation::Clear()
{
    for (const Due& due : queue)
    {
        free_slots.push_back(due.slot);
    }

    lost += queue.size();
    queue.clear();
}
