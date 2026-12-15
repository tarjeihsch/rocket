#pragma once

#include <vector>

#include <NetTypes.h>

struct NetSimSettings
{
    float latency_ms = 0.0f;
    float jitter_ms = 0.0f;
    float loss = 0.0f;
    float duplicate = 0.0f;

    bool IsActive() const
    {
        return latency_ms > 0.0f || jitter_ms > 0.0f || loss > 0.0f || duplicate > 0.0f;
    }
};

namespace Net
{
    // The net_sim_ variables. All zero in Dist, which has no simulator.
    NetSimSettings GetSimSettings();

    // Puts network conditions on the send path of a datagram IO: it loses, duplicates and
    // delays datagrams as the settings say. A delayed datagram waits in a pool, allocated the
    // first time one waits, until a Flush at or after its time sends it. Datagrams due at the
    // same time leave in the order they were sent.
    class Simulator
    {
    public:
        static constexpr u32 Capacity = 2048;

        explicit Simulator(u64 seed = 0x9e3779b97f4a7c15ull);

        // Hands the datagram on now, holds it, or loses it. Returns what the IO returned, or
        // true when the datagram was held or lost on purpose.
        bool Send(const NetDatagramIO& io, const NetAddress& to, std::span<const u8> bytes, double now, const NetSimSettings& settings);

        // Sends every held datagram whose time has come.
        void Flush(const NetDatagramIO& io, double now);

        // Drops what is held, which is lost.
        void Clear();

        u32 GetHeld() const
        {
            return static_cast<u32>(queue.size());
        }

        // Lost on purpose, and lost because the pool was full.
        u64 GetLost() const
        {
            return lost;
        }

        u64 GetOverflowed() const
        {
            return overflowed;
        }

    private:
        struct Held
        {
            NetAddress to;
            u32 size = 0;
            u8 bytes[NET_MAX_DATAGRAM_BYTES];
        };

        struct Due
        {
            double time;
            u64 order;
            u32 slot;
        };

        static bool Later(const Due& a, const Due& b);

        bool Hold(const NetAddress& to, std::span<const u8> bytes, double time);
        float NextFloat();

        std::vector<Held> slots;
        std::vector<u32> free_slots;
        std::vector<Due> queue;
        u64 state;
        u64 order = 0;
        u64 lost = 0;
        u64 overflowed = 0;
    };
}
