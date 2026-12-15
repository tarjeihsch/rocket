#include <Net.h>

#include <cstring>

#include <Assertion.h>

struct Net::MemoryNetwork::Host
{
    struct Datagram
    {
        NetAddress from;
        u32 size = 0;
        u8 bytes[NET_MAX_DATAGRAM_BYTES];
    };

    MemoryNetwork* network = nullptr;
    NetAddress address;
    std::vector<Datagram> queue;
    u32 head = 0;
    u32 count = 0;
};

Net::MemoryNetwork::MemoryNetwork(u32 max_hosts, u32 queue_length)
    : max_hosts(max_hosts), queue_length(queue_length)
{
    hosts.reserve(max_hosts);
}

Net::MemoryNetwork::~MemoryNetwork() = default;

Net::MemoryNetwork::Host* Net::MemoryNetwork::Find(const NetAddress& address)
{
    for (Host& host : hosts)
    {
        if (host.address == address)
        {
            return &host;
        }
    }

    return nullptr;
}

const Net::MemoryNetwork::Host* Net::MemoryNetwork::Find(const NetAddress& address) const
{
    return const_cast<MemoryNetwork*>(this)->Find(address);
}

NetDatagramIO Net::MemoryNetwork::Attach(const NetAddress& address)
{
    ensure(address.IsValid() && Find(address) == nullptr && hosts.size() < max_hosts);

    if (!address.IsValid() || Find(address) != nullptr || hosts.size() >= max_hosts)
    {
        return {};
    }

    Host& host = hosts.emplace_back();
    host.network = this;
    host.address = address;
    host.queue.resize(queue_length);

    return { &host, &MemoryNetwork::Send, &MemoryNetwork::Receive };
}

u32 Net::MemoryNetwork::GetQueued(const NetAddress& address) const
{
    const Host* host = Find(address);

    return host != nullptr ? host->count : 0;
}

u64 Net::MemoryNetwork::GetLost() const
{
    return lost;
}

bool Net::MemoryNetwork::Send(void* user, const NetAddress& to, std::span<const u8> bytes)
{
    Host& sender = *static_cast<Host*>(user);
    MemoryNetwork& network = *sender.network;

    if (bytes.size() > NET_MAX_DATAGRAM_BYTES)
    {
        return false;
    }

    Host* receiver = network.Find(to);

    if (receiver == nullptr || receiver->count == receiver->queue.size())
    {
        ++network.lost;
        return true;
    }

    const u32 tail = static_cast<u32>((receiver->head + receiver->count) % receiver->queue.size());
    Host::Datagram& datagram = receiver->queue[tail];
    datagram.from = sender.address;
    datagram.size = static_cast<u32>(bytes.size());
    std::memcpy(datagram.bytes, bytes.data(), bytes.size());
    ++receiver->count;

    return true;
}

u32 Net::MemoryNetwork::Receive(void* user, NetAddress& from, std::span<u8> buffer)
{
    Host& host = *static_cast<Host*>(user);

    while (host.count > 0)
    {
        const Host::Datagram& datagram = host.queue[host.head];
        host.head = static_cast<u32>((host.head + 1) % host.queue.size());
        --host.count;

        if (datagram.size == 0 || datagram.size > buffer.size())
        {
            ++host.network->lost;
            continue;
        }

        from = datagram.from;
        std::memcpy(buffer.data(), datagram.bytes, datagram.size);

        return datagram.size;
    }

    return 0;
}
