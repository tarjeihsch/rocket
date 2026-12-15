// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <CommandLine.h>
#include <Jobs/JobSystem.h>
#include <Jobs/Task.h>
#include <Module.h>
#include <Net.h>

#include "NetConnection.h"
#include "NetSimulator.h"
#include "NetSocket.h"

using Clock = std::chrono::steady_clock;

// Loopback delivers at once, but not always by the time sendto returns.
static u32 ReceiveWithin(Net::Socket& socket, NetAddress& from, std::span<u8> buffer, int milliseconds = 1000)
{
    const Clock::time_point end = Clock::now() + std::chrono::milliseconds(milliseconds);

    do
    {
        const u32 size = socket.Receive(from, buffer);

        if (size > 0)
        {
            return size;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (Clock::now() < end);

    return 0;
}

static std::span<const u8> Text(const char* text)
{
    return { reinterpret_cast<const u8*>(text), std::strlen(text) };
}

static bool Holds(std::span<const u8> buffer, u32 size, const char* text)
{
    return size == std::strlen(text) && std::memcmp(buffer.data(), text, size) == 0;
}

static void TestAddresses()
{
    const NetAddress v4 = NetAddress::IPv4(192, 168, 1, 20, 7777);
    assert(v4.IsValid() && v4.family == NetFamily::IPv4);
    assert(v4.ToString() == "192.168.1.20:7777");
    assert(!NetAddress{}.IsValid());
    assert(NetAddress{}.ToString() == "none");

    NetAddress parsed;
    assert(NetAddress::Parse("192.168.1.20:7777", parsed) && parsed == v4);
    assert(NetAddress::Parse("192.168.1.20", parsed, 7777) && parsed == v4);
    assert(NetAddress::Parse("192.168.1.20", parsed) && parsed.port == 0);

    assert(NetAddress::Parse("[::1]:5000", parsed) && parsed == NetAddress::Loopback(NetFamily::IPv6, 5000));
    assert(NetAddress::Parse("::1", parsed, 5000) && parsed == NetAddress::Loopback(NetFamily::IPv6, 5000));
    assert(parsed.ToString() == "[::1]:5000");

    assert(NetAddress::Parse("[fe80::1%3]:9", parsed) && parsed.family == NetFamily::IPv6 && parsed.scope == 3 && parsed.port == 9);
    assert(parsed.ToString() == "[fe80::1%3]:9");

    // A mapped address is the IPv4 peer it maps.
    assert(NetAddress::Parse("[::ffff:192.168.1.20]:7777", parsed) && parsed == v4);

    for (const char* bad : { "", ":7777", "[]:1", "[::1", "[::1]x", "1.2.3.4:", "1.2.3.4:0", "1.2.3.4:65536", "1.2.3.4:12a", "1.2.3", "300.1.1.1",
             "localhost", "fe80::1%", "fe80::1%x", "1.2.3.4%1" })
    {
        assert(!NetAddress::Parse(bad, parsed, 1));
    }

    assert(NetAddress::Loopback(NetFamily::IPv4, 1) == NetAddress::IPv4(127, 0, 0, 1, 1));
    assert(NetAddress::Loopback(NetFamily::IPv4, 1).GetHash() != NetAddress::Loopback(NetFamily::IPv4, 2).GetHash());
    assert(NetAddress::Loopback(NetFamily::IPv4, 1).GetHash() != NetAddress::Loopback(NetFamily::IPv6, 1).GetHash());
    assert(NetAddress::IPv4(1, 2, 3, 4, 5).GetHash() == NetAddress::IPv4(1, 2, 3, 4, 5).GetHash());
}

static void TestSplitHostPort()
{
    std::string_view host;
    u16 port = 0;

    assert(Net::SplitHostPort("example.com", 7777, host, port) && host == "example.com" && port == 7777);
    assert(Net::SplitHostPort("example.com:80", 7777, host, port) && host == "example.com" && port == 80);
    assert(Net::SplitHostPort("[2001:db8::1]:65535", 7777, host, port) && host == "2001:db8::1" && port == 65535);
    assert(Net::SplitHostPort("[2001:db8::1]", 7777, host, port) && host == "2001:db8::1" && port == 7777);
    assert(Net::SplitHostPort("2001:db8::1", 7777, host, port) && host == "2001:db8::1" && port == 7777);

    for (const char* bad : { "", ":80", "[]", "[::1", "[::1]80", "host:", "host:0", "host:65536", "host:123456", "host:-1", "host:8 0" })
    {
        assert(!Net::SplitHostPort(bad, 7777, host, port));
    }
}

static void TestSocketIPv4()
{
    Net::Socket a;
    Net::Socket b;
    assert(a.Open({ .ipv4_only = true }) && a.GetFamily() == NetFamily::IPv4 && a.GetPort() != 0);
    assert(b.Open({ .buffer_bytes = 1 << 20, .ipv4_only = true }) && b.GetPort() != 0 && b.GetPort() != a.GetPort());

    u8 buffer[NET_MAX_DATAGRAM_BYTES];
    NetAddress from;

    // Nothing waiting: returns at once.
    const Clock::time_point start = Clock::now();

    for (int i = 0; i < 1000; ++i)
    {
        assert(a.Receive(from, buffer) == 0);
    }

    assert(Clock::now() - start < std::chrono::milliseconds(500));

    assert(a.Send(NetAddress::Loopback(NetFamily::IPv4, b.GetPort()), Text("hello")));
    const u32 size = ReceiveWithin(b, from, buffer);
    assert(Holds(buffer, size, "hello"));
    assert(from == NetAddress::Loopback(NetFamily::IPv4, a.GetPort()));

    // Every one of a burst arrives, whole.
    for (u32 index = 0; index < 100; ++index)
    {
        u8 datagram[NET_MAX_PACKET_BYTES];
        std::memset(datagram, static_cast<int>(index), sizeof(datagram));
        assert(b.Send(from, std::span<const u8>(datagram, 1 + index * 11)));
    }

    u32 received = 0;
    u64 seen = 0;

    while (received < 100 && ReceiveWithin(a, from, buffer) > 0)
    {
        const u32 index = buffer[0];
        assert(index < 100);
        seen |= index < 64 ? 1ull << index : 0;
        ++received;
    }

    assert(received == 100 && seen == ~0ull);
    assert(from == NetAddress::Loopback(NetFamily::IPv4, b.GetPort()));

    // An IPv4 socket cannot reach an IPv6 address.
    assert(!a.Send(NetAddress::Loopback(NetFamily::IPv6, b.GetPort()), Text("no")));
    assert(!a.Send(NetAddress{}, Text("no")));

    // The same port twice is refused.
    Net::Socket same;
    assert(!same.Open({ .port = a.GetPort(), .ipv4_only = true }) && !same.IsOpen());

    a.Close();
    assert(!a.IsOpen() && a.Receive(from, buffer) == 0 && !a.Send(from, Text("closed")));
}

static void TestSocketDualStack()
{
    Net::Socket dual;
    assert(dual.Open({}) && dual.GetPort() != 0);

    if (dual.GetFamily() != NetFamily::IPv6)
    {
        std::printf("  No IPv6 here: the dual-stack cases are skipped\n");
        return;
    }

    u8 buffer[NET_MAX_DATAGRAM_BYTES];
    NetAddress from;

    // An IPv4 peer is seen as IPv4, and answered as one.
    Net::Socket v4;
    assert(v4.Open({ .ipv4_only = true }));
    assert(v4.Send(NetAddress::Loopback(NetFamily::IPv4, dual.GetPort()), Text("from v4")));
    assert(Holds(buffer, ReceiveWithin(dual, from, buffer), "from v4"));
    assert(from == NetAddress::Loopback(NetFamily::IPv4, v4.GetPort()));

    assert(dual.Send(from, Text("to v4")));
    assert(Holds(buffer, ReceiveWithin(v4, from, buffer), "to v4"));
    assert(from == NetAddress::Loopback(NetFamily::IPv4, dual.GetPort()));

    // And an IPv6 peer as IPv6.
    Net::Socket v6;
    assert(v6.Open({}) && v6.GetFamily() == NetFamily::IPv6);
    assert(v6.Send(NetAddress::Loopback(NetFamily::IPv6, dual.GetPort()), Text("from v6")));
    assert(Holds(buffer, ReceiveWithin(dual, from, buffer), "from v6"));
    assert(from == NetAddress::Loopback(NetFamily::IPv6, v6.GetPort()));

    assert(dual.Send(from, Text("to v6")));
    assert(Holds(buffer, ReceiveWithin(v6, from, buffer), "to v6"));
}

static void TestPortUnreachable()
{
    Net::Socket socket;
    Net::Socket peer;
    assert(socket.Open({}) && peer.Open({}));

    // A port nobody has: the system answers with ICMP port unreachable.
    Net::Socket gone;
    assert(gone.Open({}));
    const u16 gone_port = gone.GetPort();
    gone.Close();

    u8 buffer[NET_MAX_DATAGRAM_BYTES];
    NetAddress from;

    for (int i = 0; i < 10; ++i)
    {
        assert(socket.Send(NetAddress::Loopback(NetFamily::IPv4, gone_port), Text("anyone?")));
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        assert(socket.Receive(from, buffer) == 0);
    }

    // The socket still receives.
    assert(peer.Send(NetAddress::Loopback(NetFamily::IPv4, socket.GetPort()), Text("still here")));
    assert(Holds(buffer, ReceiveWithin(socket, from, buffer), "still here"));
}

static void TestOversized()
{
    Net::Socket socket;
    Net::Socket peer;
    assert(socket.Open({}) && peer.Open({}));

    const NetAddress to = NetAddress::Loopback(NetFamily::IPv4, socket.GetPort());
    std::vector<u8> large(NET_MAX_DATAGRAM_BYTES + 1, 7);
    assert(!peer.Send(to, large));

    // Larger than the buffer it is read into: dropped, and the next one read.
    assert(peer.Send(to, std::span<const u8>(large.data(), NET_MAX_PACKET_BYTES)));
    assert(peer.Send(to, Text("small")));

    u8 buffer[64];
    NetAddress from;
    assert(Holds(buffer, ReceiveWithin(socket, from, buffer), "small"));
}

static void TestSocketIO()
{
    Net::Socket a;
    Net::Socket b;
    assert(a.Open({}) && b.Open({}));

    const NetDatagramIO io_a = a.GetIO();
    const NetDatagramIO io_b = b.GetIO();
    assert(io_a.send(io_a.user, NetAddress::Loopback(NetFamily::IPv4, b.GetPort()), Text("through io")));

    u8 buffer[NET_MAX_DATAGRAM_BYTES];
    NetAddress from;
    u32 size = 0;

    for (int i = 0; i < 1000 && size == 0; ++i)
    {
        size = io_b.receive(io_b.user, from, buffer);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    assert(Holds(buffer, size, "through io"));
    assert(from == NetAddress::Loopback(NetFamily::IPv4, a.GetPort()));
}

static void TestResolve()
{
    NetAddress address = RunBlocking(Net::Resolve("127.0.0.1:5000", 7777, false));
    assert(address == NetAddress::IPv4(127, 0, 0, 1, 5000));

    address = RunBlocking(Net::Resolve("localhost", 7777, false));
    assert(address == NetAddress::Loopback(NetFamily::IPv4, 7777) || address == NetAddress::Loopback(NetFamily::IPv6, 7777));

    address = RunBlocking(Net::Resolve("localhost:80", 7777, true));
    assert(address == NetAddress::Loopback(NetFamily::IPv4, 80));

    address = RunBlocking(Net::Resolve("[::1]:9", 7777, false));
    assert(address == NetAddress::Loopback(NetFamily::IPv6, 9));

    assert(!RunBlocking(Net::Resolve("[::1]:9", 7777, true)).IsValid());
    assert(!RunBlocking(Net::Resolve("", 7777, false)).IsValid());
    assert(!RunBlocking(Net::Resolve("localhost:0", 7777, false)).IsValid());

    // A name that is never registered.
    assert(!RunBlocking(Net::Resolve("rocket.invalid", 7777, false)).IsValid());
}

namespace
{
    struct Recorder
    {
        struct Sent
        {
            NetAddress to;
            std::vector<u8> bytes;
        };

        std::vector<Sent> sent;

        NetDatagramIO GetIO()
        {
            return { this,
                [](void* user, const NetAddress& to, std::span<const u8> bytes)
                {
                    static_cast<Recorder*>(user)->sent.push_back({ to, std::vector<u8>(bytes.begin(), bytes.end()) });
                    return true;
                },
                nullptr };
        }
    };

    std::span<const u8> Index(u32& index)
    {
        return { reinterpret_cast<const u8*>(&index), sizeof(index) };
    }

    u32 IndexOf(const Recorder::Sent& sent)
    {
        u32 index = 0;
        assert(sent.bytes.size() == sizeof(index));
        std::memcpy(&index, sent.bytes.data(), sizeof(index));

        return index;
    }
}

static void TestSimulator()
{
    const NetAddress to = NetAddress::IPv4(10, 0, 0, 1, 1);

    // Off: straight through.
    {
        Recorder recorder;
        Net::Simulator simulator;
        u32 index = 1;
        assert(simulator.Send(recorder.GetIO(), to, Index(index), 0.0, {}));
        assert(recorder.sent.size() == 1 && recorder.sent[0].to == to && IndexOf(recorder.sent[0]) == 1 && simulator.GetHeld() == 0);
    }

    // Latency: each one leaves at its time, and those due together in the order sent.
    {
        Recorder recorder;
        Net::Simulator simulator;
        const NetSimulationSettings settings{ .latency_ms = 50.0f };

        for (u32 index = 0; index < 10; ++index)
        {
            assert(simulator.Send(recorder.GetIO(), to, Index(index), index < 5 ? 0.0 : 0.010, settings));
        }

        assert(recorder.sent.empty() && simulator.GetHeld() == 10);
        simulator.Flush(recorder.GetIO(), 0.0499);
        assert(recorder.sent.empty());
        simulator.Flush(recorder.GetIO(), 0.050);
        assert(recorder.sent.size() == 5);
        simulator.Flush(recorder.GetIO(), 0.0601);
        assert(recorder.sent.size() == 10 && simulator.GetHeld() == 0);

        for (u32 index = 0; index < 10; ++index)
        {
            assert(IndexOf(recorder.sent[index]) == index);
        }
    }

    // Jitter: delays spread over latency ± jitter, and reorder.
    {
        Recorder recorder;
        Net::Simulator simulator(1);
        const NetSimulationSettings settings{ .latency_ms = 50.0f, .jitter_ms = 20.0f };
        const u32 count = 1000;

        for (u32 index = 0; index < count; ++index)
        {
            simulator.Send(recorder.GetIO(), to, Index(index), index * 0.001, settings);
        }

        simulator.Flush(recorder.GetIO(), count * 0.001 + 0.0299);
        assert(recorder.sent.size() < count);
        simulator.Flush(recorder.GetIO(), count * 0.001 + 0.070);
        assert(recorder.sent.size() == count);

        u32 reordered = 0;

        for (u32 position = 1; position < count; ++position)
        {
            reordered += IndexOf(recorder.sent[position]) < IndexOf(recorder.sent[position - 1]) ? 1 : 0;
        }

        assert(reordered > count / 10);

        // None left before latency - jitter, and none held past latency + jitter.
        Recorder early;
        Net::Simulator again(1);

        for (u32 index = 0; index < count; ++index)
        {
            again.Send(early.GetIO(), to, Index(index), 0.0, settings);
        }

        again.Flush(early.GetIO(), 0.0299);
        assert(early.sent.empty());
        again.Flush(early.GetIO(), 0.0701);
        assert(early.sent.size() == count);
    }

    // Loss and duplication, at their rates.
    {
        Recorder recorder;
        Net::Simulator simulator(2);
        const u32 count = 100000;

        for (u32 index = 0; index < count; ++index)
        {
            simulator.Send(recorder.GetIO(), to, Index(index), 0.0, { .loss = 0.25f });
        }

        const double kept = static_cast<double>(recorder.sent.size()) / count;
        assert(kept > 0.74 && kept < 0.76);
        assert(simulator.GetLost() == count - recorder.sent.size());

        recorder.sent.clear();

        for (u32 index = 0; index < count; ++index)
        {
            simulator.Send(recorder.GetIO(), to, Index(index), 0.0, { .duplicate = 0.1f });
        }

        const double copies = static_cast<double>(recorder.sent.size()) / count;
        assert(copies > 1.09 && copies < 1.11);
    }

    // A full pool loses the rest, and Clear loses what is held.
    {
        Recorder recorder;
        Net::Simulator simulator;
        const NetSimulationSettings settings{ .latency_ms = 1000.0f };

        for (u32 index = 0; index < Net::Simulator::Capacity + 10; ++index)
        {
            assert(simulator.Send(recorder.GetIO(), to, Index(index), 0.0, settings));
        }

        assert(simulator.GetHeld() == Net::Simulator::Capacity && simulator.GetOverflowed() == 10);

        simulator.Clear();
        assert(simulator.GetHeld() == 0 && simulator.GetLost() == Net::Simulator::Capacity);
        simulator.Flush(recorder.GetIO(), 10.0);
        assert(recorder.sent.empty());

        u32 index = 0;
        simulator.Send(recorder.GetIO(), to, Index(index), 0.0, settings);
        simulator.Flush(recorder.GetIO(), 1.0);
        assert(recorder.sent.size() == 1);
    }

    // The variables, which are all off until set.
    assert(!Net::GetSimSettings().IsActive());
}

namespace
{
    const Clock::time_point Start = Clock::now();

    double Now()
    {
        return std::chrono::duration<double>(Clock::now() - Start).count();
    }

    NetAddress Loopback(u16 port)
    {
        return NetAddress::Loopback(NetFamily::IPv4, port);
    }

    struct Peer
    {
        struct Event
        {
            bool connected;
            ConnectionId id;
            DisconnectReason reason;
            double time;
        };

        std::unique_ptr<Net::Endpoint> endpoint;
        std::vector<Event> events;
        double now = 0.0;
        double next_send = 0.0;

        // For connection 0: how often each sequence was written, and reported acked or lost.
        std::vector<u8> written = std::vector<u8>(65536);
        std::vector<u8> acked = std::vector<u8>(65536);
        std::vector<u8> lost = std::vector<u8>(65536);
        u32 reads = 0;
        u32 bad_reads = 0;
        bool refuse_odd = false;

        NetHandler Handler()
        {
            NetHandler handler;
            handler.user = this;
            handler.connected = [](void* user, ConnectionId id)
            {
                Peer& peer = *static_cast<Peer*>(user);
                peer.events.push_back({ true, id, DisconnectReason::None, peer.now });
            };
            handler.disconnected = [](void* user, ConnectionId id, DisconnectReason reason)
            {
                Peer& peer = *static_cast<Peer*>(user);
                peer.events.push_back({ false, id, reason, peer.now });
            };
            handler.write = [](void* user, ConnectionId id, u16 sequence, ArchiveWriter& writer)
            {
                Peer& peer = *static_cast<Peer*>(user);
                writer.WriteBits(sequence, 16);
                writer.WriteBits(0xabcdef, 24);

                if (id == 0)
                {
                    ++peer.written[sequence];
                }
            };
            handler.read = [](void* user, ConnectionId, u16 sequence, bool, ArchiveReader& reader)
            {
                Peer& peer = *static_cast<Peer*>(user);
                const u32 written = reader.ReadBits(16);
                const u32 marker = reader.ReadBits(24);
                ++peer.reads;

                // A keepalive has no section.
                if (!reader.IsError() && (written != sequence || marker != 0xabcdef))
                {
                    ++peer.bad_reads;
                }

                return !(peer.refuse_odd && sequence % 2 == 1);
            };
            handler.delivered = [](void* user, ConnectionId id, u16 sequence, bool acked)
            {
                Peer& peer = *static_cast<Peer*>(user);

                if (id == 0)
                {
                    ++(acked ? peer.acked : peer.lost)[sequence];
                }
            };

            return handler;
        }

        u32 Count(bool connected, DisconnectReason reason = DisconnectReason::None) const
        {
            u32 count = 0;

            for (const Event& event : events)
            {
                count += event.connected == connected && (connected || event.reason == reason) ? 1 : 0;
            }

            return count;
        }

        u16 Port() const
        {
            return endpoint->GetPort();
        }
    };

    // Each peer receives and updates, and sends to every connection that is up when send is
    // true and its interval has passed.
    void Step(std::initializer_list<Peer*> peers, double send_interval)
    {
        const double now = Now();

        for (Peer* peer : peers)
        {
            peer->now = now;
            peer->endpoint->Receive(now);
            peer->endpoint->Update(now);

            if (send_interval >= 0.0 && now >= peer->next_send)
            {
                peer->next_send = now + send_interval;

                for (ConnectionId id = 0; id < 8; ++id)
                {
                    peer->endpoint->Send(id, now);
                }
            }
        }
    }

    // Steps the peers in real time for the seconds given. A negative interval sends nothing.
    void Run(std::initializer_list<Peer*> peers, double seconds, double send_interval = 0.01)
    {
        const double end = Now() + seconds;

        while (Now() < end)
        {
            Step(peers, send_interval);
            std::this_thread::yield();
        }
    }

    EndpointSettings Settings(u32 max_connections = 1, NetSimulationSettings simulate = {})
    {
        EndpointSettings settings;
        settings.protocol = 0x1234;
        settings.max_connections = max_connections;
        settings.simulate = simulate;

        return settings;
    }

    void MakeServer(Peer& peer, const EndpointSettings& settings)
    {
        peer.endpoint = std::make_unique<Net::Endpoint>(settings, peer.Handler());
        assert(peer.endpoint->Listen(0) && peer.Port() != 0);
    }

    void MakeClient(Peer& peer, const EndpointSettings& settings)
    {
        peer.endpoint = std::make_unique<Net::Endpoint>(settings, peer.Handler());
    }

    template<typename Write>
    std::vector<u8> Craft(Net::PacketType type, u64 seed, u32 pad_to, Write write)
    {
        std::vector<u8> datagram(NET_MAX_PACKET_BYTES);
        ArchiveWriter writer(std::span<u8>(datagram.data() + Net::CheckBytes, datagram.size() - Net::CheckBytes));
        writer.WriteBits(static_cast<u32>(type), Net::TypeBits);
        write(writer);

        u32 size = Net::CheckBytes + static_cast<u32>(writer.Finish().size());
        std::memset(datagram.data() + size, 0, datagram.size() - size);
        datagram.resize(pad_to > size ? pad_to : size);
        Net::StoreCheck(datagram.data(), Net::ComputeCheck(std::span<const u8>(datagram.data() + Net::CheckBytes, datagram.size() - Net::CheckBytes), seed));

        return datagram;
    }
}

static void TestSequences()
{
    assert(Net::SequenceGreater(1, 0) && !Net::SequenceGreater(0, 1) && !Net::SequenceGreater(5, 5));
    assert(Net::SequenceGreater(0, 65535) && Net::SequenceGreater(10, 65000) && !Net::SequenceGreater(65000, 10));
    assert(Net::SequenceGreater(32767, 0) && !Net::SequenceGreater(32768, 0));
}

static void TestHandshake()
{
    Peer server;
    Peer client;
    MakeServer(server, Settings(4));
    MakeClient(client, Settings());

    client.endpoint->Connect(Loopback(server.Port()));
    assert(client.endpoint->GetState(0) == ConnectionState::Connecting);

    Run({ &server, &client }, 0.3);

    assert(client.events.size() == 1 && client.events[0].connected && client.events[0].id == 0);
    assert(server.events.size() == 1 && server.events[0].connected && server.events[0].id == 0);
    assert(client.endpoint->GetState(0) == ConnectionState::Connected && server.endpoint->GetState(0) == ConnectionState::Connected);
    assert(client.endpoint->GetAddress(0) == Loopback(server.Port()) && server.endpoint->GetAddress(0) == Loopback(client.Port()));
    assert(server.endpoint->GetState(1) == ConnectionState::Disconnected);
    assert(client.reads > 0 && server.reads > 0 && client.bad_reads == 0 && server.bad_reads == 0);

    // A second client takes the next slot.
    Peer second;
    MakeClient(second, Settings());
    second.endpoint->Connect(Loopback(server.Port()));
    Run({ &server, &client, &second }, 0.3);
    assert(second.Count(true) == 1 && server.Count(true) == 2 && server.events[1].id == 1);
    assert(server.endpoint->GetAddress(1) == Loopback(second.Port()));

    for (const EndpointStats& stats : { server.endpoint->GetEndpointStats(), client.endpoint->GetEndpointStats() })
    {
        for (u64 dropped : stats.dropped)
        {
            assert(dropped == 0);
        }
    }
}

static void TestDenied()
{
    // Full.
    {
        Peer server;
        Peer first;
        Peer second;
        MakeServer(server, Settings(1));
        MakeClient(first, Settings());
        MakeClient(second, Settings());

        first.endpoint->Connect(Loopback(server.Port()));
        Run({ &server, &first }, 0.2);
        second.endpoint->Connect(Loopback(server.Port()));
        Run({ &server, &first, &second }, 0.2);

        assert(first.Count(true) == 1 && server.Count(true) == 1);
        assert(second.events.size() == 1 && second.Count(false, DisconnectReason::Full) == 1);
        assert(second.endpoint->GetState(0) == ConnectionState::Disconnected);
    }

    // A different protocol.
    {
        Peer server;
        Peer client;
        MakeServer(server, Settings(4));
        EndpointSettings other = Settings();
        other.protocol = 0x4321;
        MakeClient(client, other);

        client.endpoint->Connect(Loopback(server.Port()));
        Run({ &server, &client }, 0.2);

        assert(client.events.size() == 1 && client.Count(false, DisconnectReason::VersionMismatch) == 1);
        assert(server.events.empty());
    }

    // Nobody there.
    {
        Net::Socket gone;
        assert(gone.Open({}));
        const u16 gone_port = gone.GetPort();
        gone.Close();

        Peer client;
        EndpointSettings settings = Settings();
        settings.connect_timeout = 0.5f;
        MakeClient(client, settings);

        client.endpoint->Connect(Loopback(gone_port));
        const double start = Now();
        Run({ &client }, 0.8);

        assert(client.events.size() == 1 && client.Count(false, DisconnectReason::Timeout) == 1);
        assert(client.events[0].time - start > 0.5 && client.events[0].time - start < 0.6);
    }

    // No port.
    {
        Peer client;
        MakeClient(client, Settings());
        client.endpoint->Connect("127.0.0.1");
        assert(client.Count(false, DisconnectReason::ResolveFailed) == 1);
    }
}

static void TestHostilePackets()
{
    Peer server;
    MakeServer(server, Settings(4));
    const NetAddress server_address = Loopback(server.Port());

    Net::Socket raw;
    assert(raw.Open({}));

    u8 buffer[NET_MAX_DATAGRAM_BYTES];
    NetAddress from;

    // Sends the datagram and steps the server until it has read it.
    auto deliver = [&](std::span<const u8> datagram)
    {
        const u64 before = server.endpoint->GetEndpointStats().datagrams_in;
        assert(raw.Send(server_address, datagram));
        const double end = Now() + 1.0;

        while (server.endpoint->GetEndpointStats().datagrams_in == before && Now() < end)
        {
            Step({ &server }, -1.0);
        }

        assert(server.endpoint->GetEndpointStats().datagrams_in == before + 1);
    };

    auto answer = [&]()
    {
        return ReceiveWithin(raw, from, buffer, 100);
    };

    const u64 client_salt = 0x1111222233334444ull;
    auto request = [&](u32 version, u64 protocol)
    {
        return Craft(Net::PacketType::ConnectionRequest, Net::HandshakeSeed, NET_MAX_PACKET_BYTES, [&](ArchiveWriter& writer)
        {
            writer.WriteBits(version, 16);
            writer.WriteBits64(protocol, 64);
            writer.WriteBits64(client_salt, 64);
        });
    };

    // A request is answered with less than it took, and a short one not at all.
    const double first_request = Now();
    std::vector<u8> datagram = request(Net::Version, 0x1234);
    deliver(datagram);
    u32 size = answer();
    assert(size > 0 && size < datagram.size() && from == server_address);

    datagram = request(Net::Version + 1, 0x1234);
    deliver(datagram);
    size = answer();
    assert(size > 0 && size < datagram.size());

    datagram = request(Net::Version, 0x1234);
    datagram.resize(NET_MAX_PACKET_BYTES - 1);
    deliver(datagram);
    assert(answer() == 0);
    assert(server.endpoint->GetEndpointStats().GetDropped(NetDrop::TooShort) == 1);

    // A response with salts the server never gave.
    datagram = Craft(Net::PacketType::ChallengeResponse, Net::HandshakeSeed, NET_MAX_PACKET_BYTES, [&](ArchiveWriter& writer)
    {
        writer.WriteBits64(client_salt, 64);
        writer.WriteBits64(0x5555666677778888ull, 64);
    });
    deliver(datagram);
    assert(answer() == 0);
    assert(server.endpoint->GetEndpointStats().GetDropped(NetDrop::Malformed) == 1);
    assert(server.endpoint->GetState(0) == ConnectionState::Disconnected);

    // A wrong check, a type that does not exist, too short, and a payload from a stranger.
    datagram = request(Net::Version, 0x1234);
    datagram[100] ^= 1;
    deliver(datagram);
    assert(server.endpoint->GetEndpointStats().GetDropped(NetDrop::Check) == 1);

    deliver(Craft(static_cast<Net::PacketType>(7), Net::HandshakeSeed, 0, [](ArchiveWriter&) {}));
    assert(server.endpoint->GetEndpointStats().GetDropped(NetDrop::UnknownType) == 1);

    const u8 tiny[4] = {};
    deliver(tiny);
    assert(server.endpoint->GetEndpointStats().GetDropped(NetDrop::TooShort) == 2);

    deliver(Craft(Net::PacketType::Payload, 0, 0, [](ArchiveWriter& writer) { writer.WriteBits(0, 16); }));
    assert(server.endpoint->GetEndpointStats().GetDropped(NetDrop::UnknownAddress) == 1);
    assert(answer() == 0);

    // One address is answered 10 times a second, however often it asks. The count starts over
    // a second after the first request.
    while (Now() - first_request < 1.05)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    for (u32 index = 0; index < 50; ++index)
    {
        deliver(request(Net::Version, 0x1234));
    }

    u32 answers = 0;

    while (answer() > 0)
    {
        ++answers;
    }

    assert(answers == 10 && server.endpoint->GetEndpointStats().GetDropped(NetDrop::RateLimited) == 40);
    assert(server.events.empty());
}

struct Measured
{
    double rtt = 0.0;
    double jitter = 0.0;
    double loss = 0.0;
    u64 duplicates = 0;
    float kbps = 0.0f;
};

// Runs a client and a server under the conditions, each sending every interval, and checks
// every packet's fate was reported once. Returns the client's estimates, averaged after the
// first half second.
static Measured RunConditions(const NetSimulationSettings& conditions, double seconds, double send_interval = 0.01)
{
    Peer server;
    Peer client;
    MakeServer(server, Settings(1, conditions));
    MakeClient(client, Settings(1, conditions));
    client.endpoint->Connect(Loopback(server.Port()));

    // The handshake can take a while through heavy loss.
    const double connect_end = Now() + 5.0;

    while ((client.Count(true) == 0 || server.Count(true) == 0) && Now() < connect_end)
    {
        Step({ &server, &client }, send_interval);
        std::this_thread::yield();
    }

    assert(client.Count(true) == 1 && server.Count(true) == 1);
    Run({ &server, &client }, 0.5, send_interval);

    Measured measured;
    const u32 samples = static_cast<u32>(seconds * 20.0);

    for (u32 sample = 0; sample < samples; ++sample)
    {
        Run({ &server, &client }, 0.05, send_interval);
        const ConnectionStats stats = client.endpoint->GetStats(0);
        measured.rtt += stats.rtt / samples;
        measured.jitter += stats.jitter / samples;
        measured.loss += stats.loss / samples;
        measured.duplicates = stats.packets_duplicate;
        measured.kbps = stats.kbps_out;
    }

    // Long enough for the last packets' fates.
    Run({ &server, &client }, 0.6, -1.0);
    assert(client.events.size() == 1 && server.events.size() == 1);

    for (Peer* peer : { &server, &client })
    {
        u32 written = 0;
        u32 acked = 0;

        for (u32 sequence = 0; sequence < 65536; ++sequence)
        {
            assert(peer->acked[sequence] + peer->lost[sequence] == peer->written[sequence]);
            written += peer->written[sequence];
            acked += peer->acked[sequence];
        }

        assert(written > 0 && peer->bad_reads == 0);

        const double rate = static_cast<double>(acked) / written;
        assert(std::fabs(rate - (1.0 - conditions.loss)) < 0.05);
    }

    return measured;
}

static void TestAcks()
{
    // Sent 10 ms apart, with at most 5 ms of jitter each way, packets keep their order.
    const Measured clean = RunConditions({ .latency_ms = 20.0f }, 1.5);
    const Measured jittered = RunConditions({ .latency_ms = 20.0f, .jitter_ms = 5.0f }, 2.0);
    const Measured slow = RunConditions({ .latency_ms = 20.0f }, 1.5, 1.0 / 30.0);
    std::printf("  RTT %.1f ms, jitter %.1f ms; with 5 ms of jitter each way, RTT %.1f ms, jitter %.1f ms; at 30 Hz, RTT %.1f ms\n",
        clean.rtt * 1000.0, clean.jitter * 1000.0, jittered.rtt * 1000.0, jittered.jitter * 1000.0, slow.rtt * 1000.0);
    std::fflush(stdout);

    // 20 ms each way, and what the loop and the system add.
    assert(clean.rtt > 0.040 && clean.rtt < 0.043 && clean.jitter < 0.002 && clean.loss == 0.0);
    // A packet that came quickly stays the newest one acked for longer, which reads 1 to 2 ms low.
    assert(jittered.rtt > 0.037 && jittered.rtt < 0.043);

    // The time a side holds an ack before its next packet is left out.
    assert(slow.rtt > 0.040 && slow.rtt < 0.043);

    // The sum of two uniform delays of ±5 ms strays from its mean by 3.3 ms on average, and the
    // system's scheduling adds up to about a millisecond, as the clean run shows.
    assert(jittered.jitter > 0.0033 * 0.75 && jittered.jitter < 0.0033 * 1.25 + 0.001);

    // About 100 packets of 24 bytes and their 28 bytes of header a second.
    assert(clean.kbps > 35.0f && clean.kbps < 50.0f);

    for (float loss : { 0.1f, 0.3f, 0.5f })
    {
        const Measured measured = RunConditions({ .latency_ms = 20.0f, .jitter_ms = 15.0f, .loss = loss, .duplicate = 0.1f }, 1.5, 0.002);
        std::printf("  %.0f%% lost each way, with reordering and duplicates: %.1f%% of packets lost\n", loss * 100.0, measured.loss * 100.0);
        std::fflush(stdout);
        assert(std::fabs(measured.loss - loss) < 0.06 && measured.duplicates > 0);
    }
}

static void TestRefused()
{
    Peer server;
    Peer client;
    MakeServer(server, Settings(1));
    MakeClient(client, Settings());
    client.refuse_odd = true;
    client.endpoint->Connect(Loopback(server.Port()));

    Run({ &server, &client }, 1.0);
    Run({ &server, &client }, 0.5, -1.0);

    u32 written = 0;

    for (u32 sequence = 0; sequence < 65536; ++sequence)
    {
        if (server.written[sequence] == 0)
        {
            continue;
        }

        ++written;
        assert(server.written[sequence] == 1);
        assert(sequence % 2 == 1 ? server.lost[sequence] == 1 && server.acked[sequence] == 0 : server.acked[sequence] == 1 && server.lost[sequence] == 0);
    }

    assert(written > 50);
}

static void TestEnding()
{
    // A graceful disconnect, from either side.
    for (bool from_client : { true, false })
    {
        Peer server;
        Peer client;
        MakeServer(server, Settings(1));
        MakeClient(client, Settings());
        client.endpoint->Connect(Loopback(server.Port()));
        Run({ &server, &client }, 0.2);

        (from_client ? client : server).endpoint->Disconnect(0);
        Run({ &server, &client }, 0.1);

        assert((from_client ? client : server).Count(false, DisconnectReason::Requested) == 1);
        assert((from_client ? server : client).Count(false, DisconnectReason::Remote) == 1);
        assert(server.endpoint->GetState(0) == ConnectionState::Disconnected && client.endpoint->GetState(0) == ConnectionState::Disconnected);
    }

    // Keepalives hold a quiet connection up, and silence ends it.
    Peer server;
    Peer client;
    EndpointSettings settings = Settings(1);
    settings.timeout = 1.0f;
    MakeServer(server, settings);
    MakeClient(client, settings);
    client.endpoint->Connect(Loopback(server.Port()));
    Run({ &server, &client }, 0.2);

    Run({ &server, &client }, 1.5, -1.0);
    assert(server.events.size() == 1 && client.events.size() == 1);

    const double silent = Now();
    Run({ &client }, 1.2);
    assert(client.Count(false, DisconnectReason::Timeout) == 1);

    // A second after the server's last keepalive, which went out up to 0.1 s before it fell silent.
    assert(client.events.back().time - silent > 0.9 && client.events.back().time - silent < 1.01);

    // The client's keepalives waited in the server's socket, so the server ends it a second
    // after the last of them.
    Run({ &server }, 1.2, -1.0);
    assert(server.Count(false, DisconnectReason::Timeout) == 1);

    // The slot is free for the next client.
    Peer next;
    MakeClient(next, settings);
    next.endpoint->Connect(Loopback(server.Port()));
    Run({ &server, &next }, 0.2);
    assert(next.Count(true) == 1 && server.Count(true) == 2 && server.events.back().id == 0);
}

static void TestManyPackets()
{
    // Past the wrap of the 16-bit sequence, as fast as the loop goes.
    Peer server;
    Peer client;
    MakeServer(server, Settings(1));
    MakeClient(client, Settings());
    client.endpoint->Connect(Loopback(server.Port()));
    Run({ &server, &client }, 0.2);

    while (client.endpoint->GetStats(0).packets_out < 70000)
    {
        Step({ &server, &client }, 0.0);
    }

    Run({ &server, &client }, 0.5, -1.0);

    const ConnectionStats stats = client.endpoint->GetStats(0);
    assert(stats.packets_lost == 0 && stats.packets_duplicate == 0 && stats.packets_stale == 0);

    for (u32 sequence = 0; sequence < 65536; ++sequence)
    {
        assert(client.acked[sequence] == client.written[sequence] && client.lost[sequence] == 0);
        client.written[sequence] = client.acked[sequence] = client.lost[sequence] = 0;
    }

    // Unanswered, a packet is lost when its slot is needed 256 packets later: 300 sent at once,
    // before any could time out.
    for (u32 index = 0; index < 300; ++index)
    {
        client.endpoint->Send(0, Now());
    }

    u32 written = 0;
    u32 lost = 0;

    for (u32 sequence = 0; sequence < 65536; ++sequence)
    {
        assert(client.lost[sequence] <= 1 && client.acked[sequence] == 0);
        written += client.written[sequence];
        lost += client.lost[sequence];
    }

    assert(written == 300 && lost == 300 - 256);

    // And the rest once their time is up, each once.
    Run({ &client }, 0.5, -1.0);

    for (u32 sequence = 0; sequence < 65536; ++sequence)
    {
        assert(client.lost[sequence] == client.written[sequence] && client.acked[sequence] == 0);
    }
}

static void TestOverSockets()
{
    Peer server;
    Peer client;
    server.endpoint = std::make_unique<Net::Endpoint>(Settings(4), server.Handler());
    client.endpoint = std::make_unique<Net::Endpoint>(Settings(), client.Handler());
    assert(server.endpoint->Listen(0) && server.endpoint->GetPort() != 0);

    client.endpoint->Connect("localhost:" + std::to_string(server.endpoint->GetPort()));
    assert(client.endpoint->GetState(0) == ConnectionState::Resolving);

    const Clock::time_point start = Clock::now();

    while (Clock::now() - start < std::chrono::seconds(3) && (server.Count(true) == 0 || client.Count(true) == 0))
    {
        while (JobSystem::Get().RunOne(JobLane::Main))
        {
        }

        for (Peer* peer : { &server, &client })
        {
            peer->now = std::chrono::duration<double>(Clock::now() - start).count();
            peer->endpoint->Receive(peer->now);
            peer->endpoint->Update(peer->now);
            peer->endpoint->Send(0, peer->now);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    assert(client.Count(true) == 1 && server.Count(true) == 1);

    client.endpoint->Disconnect(0);
    const Clock::time_point end = Clock::now();

    while (Clock::now() - end < std::chrono::seconds(1) && server.Count(false, DisconnectReason::Remote) == 0)
    {
        server.endpoint->Receive(std::chrono::duration<double>(Clock::now() - start).count());
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    assert(server.Count(false, DisconnectReason::Remote) == 1);

    // A name that is never registered.
    Peer lost;
    lost.endpoint = std::make_unique<Net::Endpoint>(Settings(), lost.Handler());
    lost.endpoint->Connect("rocket.invalid:1");

    while (Clock::now() - end < std::chrono::seconds(5) && lost.events.empty())
    {
        JobSystem::Get().RunOne(JobLane::Main);
        lost.endpoint->Update(0.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    assert(lost.Count(false, DisconnectReason::ResolveFailed) == 1);
}

static void Timed(const char* name, void (*test)())
{
    const Clock::time_point start = Clock::now();
    test();
    std::printf("%s: %.0f ms\n", name, std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    std::fflush(stdout);
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("NetModule"));

    Timed("TestAddresses", TestAddresses);
    Timed("TestSplitHostPort", TestSplitHostPort);
    Timed("TestSocketIPv4", TestSocketIPv4);
    Timed("TestSocketDualStack", TestSocketDualStack);
    Timed("TestPortUnreachable", TestPortUnreachable);
    Timed("TestOversized", TestOversized);
    Timed("TestSocketIO", TestSocketIO);
    Timed("TestResolve", TestResolve);
    Timed("TestSimulator", TestSimulator);
    Timed("TestSequences", TestSequences);
    Timed("TestHandshake", TestHandshake);
    Timed("TestDenied", TestDenied);
    Timed("TestHostilePackets", TestHostilePackets);
    Timed("TestAcks", TestAcks);
    Timed("TestRefused", TestRefused);
    Timed("TestEnding", TestEnding);
    Timed("TestManyPackets", TestManyPackets);
    Timed("TestOverSockets", TestOverSockets);

    Module::Unregister(Module::GetModule("NetModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("Net tests passed\n");

    return 0;
}
