#pragma once

#include <vector>

#include <NetTypes.h>

namespace Net
{
    // Hosts in one process that pass datagrams to each other through memory, for tests. Each
    // host has an address and a queue of what was sent to it. A datagram is lost when no host
    // has its address or the host's queue is full, as UDP loses it. Allocates only when
    // created.
    class MemoryNetwork
    {
    public:
        explicit MemoryNetwork(u32 max_hosts = 64, u32 queue_length = 256);
        ~MemoryNetwork();

        MemoryNetwork(const MemoryNetwork&) = delete;
        MemoryNetwork& operator=(const MemoryNetwork&) = delete;

        // The IO of a new host at the address, which no other host may have. It is valid for
        // the life of the network.
        NetDatagramIO Attach(const NetAddress& address);

        u32 GetQueued(const NetAddress& address) const;
        u64 GetLost() const;

    private:
        struct Host;

        Host* Find(const NetAddress& address);
        const Host* Find(const NetAddress& address) const;

        static bool Send(void* user, const NetAddress& to, std::span<const u8> bytes);
        static u32 Receive(void* user, NetAddress& from, std::span<u8> buffer);

        std::vector<Host> hosts;
        u32 max_hosts;
        u32 queue_length;
        u64 lost = 0;
    };
}
