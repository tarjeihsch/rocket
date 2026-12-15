// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <CommandLine.h>
#include <Jobs/JobSystem.h>
#include <Jobs/Task.h>
#include <Module.h>
#include <Net.h>

#include "NetConnection.h"
#include "NetSimulation.h"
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
        size = io_b.receive(io_b.user, from, std::span<u8>(buffer));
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

static void TestSimulation()
{
    const NetAddress to = NetAddress::IPv4(10, 0, 0, 1, 1);

    // Off: straight through.
    {
        Recorder recorder;
        Net::Simulation simulator;
        u32 index = 1;
        assert(simulator.Send(recorder.GetIO(), to, Index(index), 0.0, {}));
        assert(recorder.sent.size() == 1 && recorder.sent[0].to == to && IndexOf(recorder.sent[0]) == 1 && simulator.GetHeld() == 0);
    }

    // Latency: each one leaves at its time, and those due together in the order sent.
    {
        Recorder recorder;
        Net::Simulation simulator;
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
        Net::Simulation simulator(1);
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
        Net::Simulation again(1);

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
        Net::Simulation simulator(2);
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
        Net::Simulation simulator;
        const NetSimulationSettings settings{ .latency_ms = 1000.0f };

        for (u32 index = 0; index < Net::Simulation::Capacity + 10; ++index)
        {
            assert(simulator.Send(recorder.GetIO(), to, Index(index), 0.0, settings));
        }

        assert(simulator.GetHeld() == Net::Simulation::Capacity && simulator.GetOverflowed() == 10);

        simulator.Clear();
        assert(simulator.GetHeld() == 0 && simulator.GetLost() == Net::Simulation::Capacity);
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

    // A message of the kind and index, 5 bytes and up to 59 more that follow from both.
    std::vector<u8> MakeMessage(Delivery delivery, u32 index)
    {
        std::vector<u8> message(5 + (index * 7 + static_cast<u32>(delivery)) % 60);
        message[0] = static_cast<u8>(delivery);
        std::memcpy(message.data() + 1, &index, 4);

        for (size_t at = 5; at < message.size(); ++at)
        {
            message[at] = static_cast<u8>(index + at);
        }

        return message;
    }

    bool ReadMessage(std::span<const u8> message, Delivery& delivery, u32& index)
    {
        if (message.size() < 5 || message[0] > static_cast<u8>(Delivery::Unreliable))
        {
            return false;
        }

        delivery = static_cast<Delivery>(message[0]);
        std::memcpy(&index, message.data() + 1, 4);
        const std::vector<u8> expected = MakeMessage(delivery, index);

        return expected.size() == message.size() && std::memcmp(expected.data(), message.data(), message.size()) == 0;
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

        // Messages received on connection 0, by kind: the ordered ones' indices in the order
        // they came, and how often each other one came.
        std::vector<u32> ordered;
        std::vector<u8> unordered = std::vector<u8>(65536);
        std::vector<u8> unreliable = std::vector<u8>(65536);
        u32 unordered_count = 0;
        u32 bad_messages = 0;

        // Every handler call but write's.
        u64 calls = 0;

        NetHandler Handler()
        {
            NetHandler handler;
            handler.user = this;
            handler.connected = [](void* user, ConnectionId id)
            {
                Peer& peer = *static_cast<Peer*>(user);
                ++peer.calls;
                peer.events.push_back({ true, id, DisconnectReason::None, peer.now });
            };
            handler.disconnected = [](void* user, ConnectionId id, DisconnectReason reason)
            {
                Peer& peer = *static_cast<Peer*>(user);
                ++peer.calls;
                peer.events.push_back({ false, id, reason, peer.now });
            };
            handler.write = [](void* user, ConnectionId id, u16 sequence, ArchiveWriter& writer)
            {
                Peer& peer = *static_cast<Peer*>(user);

                if (id == 0)
                {
                    ++peer.written[sequence];
                }

                // Messages can leave too little of the packet, and then the section is left out.
                if (writer.GetBitsAvailable() >= 40)
                {
                    writer.WriteBits(sequence, 16);
                    writer.WriteBits(0xabcdef, 24);
                }
            };
            handler.read = [](void* user, ConnectionId, u16 sequence, bool, ArchiveReader& reader)
            {
                Peer& peer = *static_cast<Peer*>(user);
                ++peer.calls;
                const u32 written = reader.ReadBits(16);
                const u32 marker = reader.ReadBits(24);
                ++peer.reads;

                // A keepalive has no section, nor a packet full of messages.
                if (!reader.IsError() && (written != sequence || marker != 0xabcdef))
                {
                    ++peer.bad_reads;
                }

                return !(peer.refuse_odd && sequence % 2 == 1);
            };
            handler.message = [](void* user, ConnectionId id, std::span<const u8> message)
            {
                Peer& peer = *static_cast<Peer*>(user);
                ++peer.calls;
                Delivery delivery;
                u32 index = 0;

                if (id != 0 || !ReadMessage(message, delivery, index))
                {
                    ++peer.bad_messages;
                    return;
                }

                if (delivery == Delivery::ReliableOrdered)
                {
                    peer.ordered.push_back(index);
                }
                else
                {
                    ++(delivery == Delivery::ReliableUnordered ? peer.unordered : peer.unreliable)[index % 65536];
                    peer.unordered_count += delivery == Delivery::ReliableUnordered ? 1 : 0;
                }
            };
            handler.delivered = [](void* user, ConnectionId id, u16 sequence, bool acked)
            {
                Peer& peer = *static_cast<Peer*>(user);
                ++peer.calls;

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

        // Four standard deviations of the share over this many packets, and 2% for packets that
        // came after they were declared lost.
        const double rate = static_cast<double>(acked) / written;
        const double spread = 4.0 * std::sqrt(conditions.loss * (1.0 - conditions.loss) / written) + 0.02;

        if (std::fabs(rate - (1.0 - conditions.loss)) >= spread)
        {
            std::printf("  %.1f%% of %u packets acked\n", rate * 100.0, written);
        }

        assert(std::fabs(rate - (1.0 - conditions.loss)) < spread);
    }

    return measured;
}

static void TestAcks()
{
    // Sent 10 ms apart, with at most 5 ms of jitter each way, packets keep their order.
    const Measured clean = RunConditions({ .latency_ms = 20.0f }, 1.5);
    const Measured jittered = RunConditions({ .latency_ms = 20.0f, .jitter_ms = 5.0f }, 2.0);
    const Measured slow = RunConditions({ .latency_ms = 20.0f }, 1.5, 1.0 / 30.0);
    std::printf("  RTT %.1f ms, jitter %.1f ms, %.1f kbps; with 5 ms of jitter each way, RTT %.1f ms, jitter %.1f ms; at 30 Hz, RTT %.1f ms\n",
        clean.rtt * 1000.0, clean.jitter * 1000.0, clean.kbps, jittered.rtt * 1000.0, jittered.jitter * 1000.0, slow.rtt * 1000.0);
    std::fflush(stdout);

    // 20 ms each way, and what the loop and the system add: a few milliseconds when the
    // machine is busy.
    assert(clean.rtt > 0.040 && clean.rtt < 0.045 && clean.jitter < 0.003 && clean.loss == 0.0);
    // A packet that came quickly stays the newest one acked for longer, which reads 1 to 2 ms low.
    assert(jittered.rtt > 0.037 && jittered.rtt < 0.045);

    // The time a side holds an ack before its next packet is left out.
    assert(slow.rtt > 0.040 && slow.rtt < 0.045);

    // The sum of two uniform delays of ±5 ms strays from its mean by 3.3 ms on average, and the
    // system's scheduling adds a millisecond or two, as the clean run shows.
    assert(jittered.jitter > 0.0033 * 0.75 && jittered.jitter < 0.0033 * 1.25 + 0.002);

    // At most 100 packets of 24 bytes and their 28 bytes of header a second, fewer when the
    // loop falls behind.
    assert(clean.kbps > 30.0f && clean.kbps < 50.0f);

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

static void TestReliableMessages()
{
    // Both ways at once, through loss, duplicates and reordering.
    const NetSimulationSettings conditions{ .latency_ms = 10.0f, .jitter_ms = 5.0f, .loss = 0.2f, .duplicate = 0.1f };
    Peer server;
    Peer client;
    MakeServer(server, Settings(1, conditions));
    MakeClient(client, Settings(1, conditions));
    client.endpoint->Connect(Loopback(server.Port()));

    while (client.Count(true) == 0 || server.Count(true) == 0)
    {
        Step({ &server, &client }, 0.005);
    }

    // Every fifth message is unordered.
    const u32 total = 12500;
    u32 queued[2] = {};
    const double end = Now() + 60.0;

    const auto done = [](const Peer& peer) { return peer.ordered.size() >= 10000 && peer.unordered_count >= 2500; };

    while (Now() < end && !(done(server) && done(client)))
    {
        Peer* peers[2] = { &server, &client };

        for (u32 side = 0; side < 2; ++side)
        {
            while (queued[side] < total && peers[side]->endpoint->GetStats(0).reliable_in_flight < Net::MessageWindow - 32)
            {
                const u32 index = queued[side]++;
                const bool ordered = index % 5 != 4;
                const Delivery delivery = ordered ? Delivery::ReliableOrdered : Delivery::ReliableUnordered;
                const u32 numbered = ordered ? index - index / 5 : index / 5;
                assert(peers[side]->endpoint->QueueMessage(0, delivery, MakeMessage(delivery, numbered)));
            }
        }

        Step({ &server, &client }, 0.005);
    }

    for (Peer* peer : { &server, &client })
    {
        assert(peer->bad_messages == 0 && peer->ordered.size() == 10000 && peer->unordered_count == 2500);

        for (u32 index = 0; index < 10000; ++index)
        {
            assert(peer->ordered[index] == index);
        }

        for (u32 index = 0; index < 2500; ++index)
        {
            assert(peer->unordered[index] == 1);
        }

        assert(peer->unordered[2500] == 0);
    }

    const ConnectionStats stats = client.endpoint->GetStats(0);
    std::printf("  12,500 reliable messages each way: %llu resent, %.1f s\n", static_cast<unsigned long long>(stats.messages_resent), Now() - (end - 60.0));
    std::fflush(stdout);
    assert(stats.messages_resent > 0 && server.events.size() == 1 && client.events.size() == 1);
}

static void TestUnreliableMessages()
{
    const NetSimulationSettings conditions{ .latency_ms = 10.0f, .jitter_ms = 5.0f, .loss = 0.2f, .duplicate = 0.3f };
    Peer server;
    Peer client;
    MakeServer(server, Settings(1, conditions));
    MakeClient(client, Settings(1, conditions));
    client.endpoint->Connect(Loopback(server.Port()));

    while (client.Count(true) == 0 || server.Count(true) == 0)
    {
        Step({ &server, &client }, 0.005);
    }

    const u32 total = 2000;

    // In batches the simulator's pool holds.
    for (u32 index = 0; index < total; ++index)
    {
        assert(client.endpoint->QueueMessage(0, Delivery::Unreliable, MakeMessage(Delivery::Unreliable, index)));
        client.endpoint->Send(0, Now());
        Step({ &server, &client }, -1.0);

        if (index % 200 == 199)
        {
            Run({ &server, &client }, 0.05, -1.0);
        }
    }

    Run({ &server, &client }, 0.2, -1.0);

    u32 arrived = 0;

    for (u32 index = 0; index < total; ++index)
    {
        assert(server.unreliable[index] <= 1);
        arrived += server.unreliable[index];
    }

    std::printf("  %u of %u unreliable messages arrived through 20%% loss\n", arrived, total);
    std::fflush(stdout);
    assert(server.bad_messages == 0 && arrived > total * 0.7 && arrived < total * 0.9);
}

static void TestMessageLimits()
{
    Peer server;
    Peer client;
    MakeServer(server, Settings(1));
    MakeClient(client, Settings());

    const std::vector<u8> message = MakeMessage(Delivery::ReliableOrdered, 0);
    assert(!client.endpoint->QueueMessage(0, Delivery::ReliableOrdered, message));

    client.endpoint->Connect(Loopback(server.Port()));
    Run({ &server, &client }, 0.2);
    assert(client.Count(true) == 1);

    // Too long, and the longest.
    std::vector<u8> longest(NET_MAX_MESSAGE_BYTES, 1);
    assert(client.endpoint->QueueMessage(0, Delivery::ReliableUnordered, longest));
    longest.push_back(1);
    assert(!client.endpoint->QueueMessage(0, Delivery::ReliableUnordered, longest));
    assert(!client.endpoint->QueueMessage(1, Delivery::ReliableUnordered, message));

    // Update sends messages at once when the application sends nothing.
    for (u32 index = 0; index < 10; ++index)
    {
        assert(client.endpoint->QueueMessage(0, Delivery::ReliableOrdered, MakeMessage(Delivery::ReliableOrdered, index)));
    }

    const double queued = Now();

    while (server.ordered.size() < 10 && Now() - queued < 0.3)
    {
        Step({ &server, &client }, -1.0);
    }

    assert(server.ordered.size() == 10 && server.bad_messages == 1 && Now() - queued < 0.05);

    // The unreliable messages for one packet: what is queued past them is refused, and what
    // the packet has no room for is dropped.
    const std::vector<u8> large(200, 2);
    u32 accepted = 0;

    for (u32 index = 0; index < 10; ++index)
    {
        accepted += client.endpoint->QueueMessage(0, Delivery::Unreliable, large) ? 1 : 0;
    }

    assert(accepted == 5 && client.endpoint->GetStats(0).unreliable_dropped == 5);
    client.endpoint->Send(0, Now());
    Run({ &server, &client }, 0.1, -1.0);
    assert(client.endpoint->GetStats(0).unreliable_dropped == 5 && server.bad_messages == 6);

    // A full window of reliable messages ends the connection.
    for (u32 index = 0; index < Net::MessageWindow; ++index)
    {
        assert(client.endpoint->QueueMessage(0, Delivery::ReliableOrdered, message));
    }

    assert(client.endpoint->GetStats(0).reliable_in_flight == Net::MessageWindow);
    assert(!client.endpoint->QueueMessage(0, Delivery::ReliableOrdered, message));
    assert(client.Count(false, DisconnectReason::Broken) == 1 && client.endpoint->GetState(0) == ConnectionState::Disconnected);

    Run({ &server }, 0.1);
    assert(server.Count(false, DisconnectReason::Remote) == 1);
}

namespace
{
    // Sits between a client and a server and passes their datagrams on, keeping some of each
    // direction's, and the session key from the challenge it saw.
    struct Relay
    {
        Net::Socket socket;
        NetAddress server;
        NetAddress client;
        u64 protocol = 0;
        u64 key = 0;
        std::vector<std::vector<u8>> to_server;
        std::vector<std::vector<u8>> to_client;
        std::mt19937_64* random = nullptr;
        u8 buffer[NET_MAX_DATAGRAM_BYTES];

        // The first 16 of each direction are kept for good, so the handshake stays in it.
        void Keep(std::vector<std::vector<u8>>& corpus, std::span<const u8> datagram)
        {
            if (corpus.size() < 256)
            {
                corpus.emplace_back(datagram.begin(), datagram.end());
            }
            else
            {
                corpus[16 + (*random)() % (corpus.size() - 16)].assign(datagram.begin(), datagram.end());
            }
        }

        void Pump(bool forward)
        {
            NetAddress from;

            while (const u32 size = socket.Receive(from, buffer))
            {
                const std::span<const u8> datagram(buffer, size);
                const bool from_server = from == server;

                if (!from_server)
                {
                    client = from;
                }

                Keep(from_server ? to_client : to_server, datagram);

                if (from_server && size > Net::CheckBytes)
                {
                    ArchiveReader reader(datagram.subspan(Net::CheckBytes));

                    if (reader.ReadBits(Net::TypeBits) == static_cast<u32>(Net::PacketType::Challenge))
                    {
                        const u64 client_salt = reader.ReadBits64(64);
                        const u64 server_salt = reader.ReadBits64(64);
                        key = Net::SessionKey(client_salt, server_salt, protocol);
                    }
                }

                if (forward && client.IsValid())
                {
                    socket.Send(from_server ? client : server, datagram);
                }
            }
        }
    };

    std::vector<u8> RandomDatagram(std::mt19937_64& random)
    {
        std::vector<u8> datagram(1 + random() % NET_MAX_DATAGRAM_BYTES);

        for (u8& byte : datagram)
        {
            byte = static_cast<u8>(random());
        }

        return datagram;
    }

    // Flips a bit, then may set bytes, cut the end or add to it, and never gives back the source.
    std::vector<u8> Mutate(std::span<const u8> source, std::mt19937_64& random)
    {
        std::vector<u8> datagram(source.begin(), source.end());
        const u32 operations = 1 + random() % 4;

        for (u32 operation = 0; operation < operations; ++operation)
        {
            switch (operation == 0 ? 0 : random() % 4)
            {
                case 0:
                    datagram[random() % datagram.size()] ^= static_cast<u8>(1u << random() % 8);
                    break;
                case 1:
                    datagram[random() % datagram.size()] = static_cast<u8>(random());
                    break;
                case 2:
                    datagram.resize(1 + random() % datagram.size());
                    break;
                default:
                    for (u32 count = random() % 64; count > 0 && datagram.size() < NET_MAX_DATAGRAM_BYTES; --count)
                    {
                        datagram.push_back(static_cast<u8>(random()));
                    }

                    break;
            }
        }

        if (datagram.size() == source.size() && std::memcmp(datagram.data(), source.data(), source.size()) == 0)
        {
            datagram[random() % datagram.size()] ^= static_cast<u8>(1u << random() % 8);
        }

        return datagram;
    }

    // Gives the datagram the check its type is sealed with, keeping the type of the original
    // nine times in ten, and never ending the connection with a Disconnect but rarely, so most
    // of the fuzzing reaches a connection that is up.
    void Reseal(std::vector<u8>& datagram, std::span<const u8> original, u64 key, std::mt19937_64& random)
    {
        if (datagram.size() < Net::CheckBytes + 1 || original.size() < Net::CheckBytes + 1)
        {
            return;
        }

        constexpr u8 TypeMask = (1u << Net::TypeBits) - 1;

        if (random() % 10 != 0)
        {
            datagram[Net::CheckBytes] = static_cast<u8>((datagram[Net::CheckBytes] & ~TypeMask) | (original[Net::CheckBytes] & TypeMask));
        }

        const std::span<const u8> body(datagram.data() + Net::CheckBytes, datagram.size() - Net::CheckBytes);
        ArchiveReader reader(body);
        const Net::PacketType type = static_cast<Net::PacketType>(reader.ReadBits(Net::TypeBits));

        if (type == Net::PacketType::Disconnect && random() % 1000 != 0)
        {
            datagram[Net::CheckBytes] = static_cast<u8>((datagram[Net::CheckBytes] & ~TypeMask) | static_cast<u8>(Net::PacketType::Payload));
        }

        const bool handshake = type == Net::PacketType::ConnectionRequest || type == Net::PacketType::Challenge
            || type == Net::PacketType::ChallengeResponse || type == Net::PacketType::Denied;
        Net::StoreCheck(datagram.data(), Net::ComputeCheck(body, handshake ? Net::HandshakeSeed : key));
    }

    void QueueSomeMessages(Peer& peer, u32& index)
    {
        if (peer.endpoint->GetState(0) != ConnectionState::Connected || peer.endpoint->GetStats(0).reliable_in_flight > 128)
        {
            return;
        }

        for (Delivery delivery : { Delivery::ReliableOrdered, Delivery::ReliableUnordered, Delivery::Unreliable })
        {
            peer.endpoint->QueueMessage(0, delivery, MakeMessage(delivery, index++));
        }
    }

    u64 TotalDropped(const EndpointStats& stats)
    {
        u64 total = 0;

        for (u64 count : stats.dropped)
        {
            total += count;
        }

        return total;
    }
}

static void TestFuzz()
{
    std::mt19937_64 random(0x5eed);
    Relay relay;
    relay.random = &random;
    relay.protocol = Settings().protocol;
    assert(relay.socket.Open({ .buffer_bytes = 4u << 20 }));

    Net::Socket stranger;
    assert(stranger.Open({}));

    std::unique_ptr<Peer> server;
    std::unique_ptr<Peer> client;
    u32 sessions = 0;
    u32 message_index = 0;

    // A new server and client, connected through the relay.
    auto connect = [&]()
    {
        server = std::make_unique<Peer>();
        client = std::make_unique<Peer>();
        MakeServer(*server, Settings(4));
        MakeClient(*client, Settings());
        relay.server = Loopback(server->Port());
        relay.client = {};
        relay.key = 0;
        client->endpoint->Connect(Loopback(relay.socket.GetPort()));
        ++sessions;

        const double end = Now() + 5.0;

        while ((client->Count(true) == 0 || server->Count(true) == 0) && Now() < end)
        {
            Step({ server.get(), client.get() }, 0.01);
            relay.Pump(true);
        }

        assert(client->Count(true) == 1 && server->Count(true) == 1 && relay.key != 0);
    };

    // Real traffic with messages both ways, which also fills the relay's corpus.
    auto converse = [&](double seconds)
    {
        const double end = Now() + seconds;

        while (Now() < end)
        {
            QueueSomeMessages(*server, message_index);
            QueueSomeMessages(*client, message_index);
            Step({ server.get(), client.get() }, 0.005);
            relay.Pump(true);
        }
    };

    connect();
    converse(0.5);

    const auto endpoint_address = [&](bool to_server)
    {
        return to_server ? relay.server : Loopback(client->Port());
    };

    // Datagrams that fail their check, from the address each endpoint knows the other by. Only
    // Receive runs, so nothing else can call a handler, and every one is counted as dropped
    // before anything after the check.
    const u32 unsealed = 400000;
    const u32 batch = 16;
    u32 sent = 0;

    while (sent < unsealed)
    {
        relay.Pump(false);

        for (bool to_server : { true, false })
        {
            Peer& target = to_server ? *server : *client;

            // Real datagrams the relay passed on before.
            target.endpoint->Receive(Now());

            const EndpointStats before = target.endpoint->GetEndpointStats();
            const u64 calls = target.calls;
            const std::vector<std::vector<u8>>& corpus = to_server ? relay.to_server : relay.to_client;

            for (u32 count = 0; count < batch; ++count)
            {
                const std::vector<u8> datagram = random() % 2 == 0 ? RandomDatagram(random) : Mutate(corpus[random() % corpus.size()], random);
                assert(relay.socket.Send(endpoint_address(to_server), datagram));
            }

            const double end = Now() + 1.0;

            while (target.endpoint->GetEndpointStats().datagrams_in < before.datagrams_in + batch && Now() < end)
            {
                target.endpoint->Receive(Now());
            }

            const EndpointStats after = target.endpoint->GetEndpointStats();

            if (after.datagrams_in != before.datagrams_in + batch || TotalDropped(after) != TotalDropped(before) + batch)
            {
                std::printf("  to the %s: %llu datagrams in, %llu dropped, of %u\n", to_server ? "server" : "client",
                    static_cast<unsigned long long>(after.datagrams_in - before.datagrams_in), static_cast<unsigned long long>(TotalDropped(after) - TotalDropped(before)), batch);
                std::fflush(stdout);
            }

            assert(after.datagrams_in == before.datagrams_in + batch);
            assert(TotalDropped(after) == TotalDropped(before) + batch);
            assert(after.GetDropped(NetDrop::Malformed) == before.GetDropped(NetDrop::Malformed));
            assert(after.GetDropped(NetDrop::RateLimited) == before.GetDropped(NetDrop::RateLimited));
            assert(target.calls == calls);
            sent += batch;
        }

        // Keeps the connection up between batches.
        if (sent % 4096 == 0)
        {
            converse(0.02);
        }
    }

    // Mutations of real datagrams sealed as their type is, so they reach the parsing behind the
    // check, and a few from a stranger. One that ends the connection starts a new session.
    const u32 sealed = 600000;
    sent = 0;

    while (sent < sealed)
    {
        for (u32 count = 0; count < batch; ++count)
        {
            const bool to_server = random() % 2 == 0;
            const std::vector<std::vector<u8>>& corpus = to_server ? relay.to_server : relay.to_client;
            const std::vector<u8>& original = corpus[random() % corpus.size()];
            std::vector<u8> datagram = Mutate(original, random);
            Reseal(datagram, original, relay.key, random);

            Net::Socket& from = to_server && random() % 8 == 0 ? stranger : relay.socket;
            assert(from.Send(endpoint_address(to_server), datagram));
        }

        sent += batch;
        QueueSomeMessages(*server, message_index);
        QueueSomeMessages(*client, message_index);
        Step({ server.get(), client.get() }, 0.005);
        relay.Pump(true);

        NetAddress ignored;
        u8 buffer[NET_MAX_DATAGRAM_BYTES];

        while (stranger.Receive(ignored, buffer) > 0)
        {
        }

        if (server->events.size() != 1 || client->events.size() != 1)
        {
            connect();
        }
    }

    // Long enough for the datagrams still waiting to be read.
    Run({ server.get(), client.get() }, 0.05);

    const EndpointStats server_stats = server->endpoint->GetEndpointStats();
    const EndpointStats client_stats = client->endpoint->GetEndpointStats();
    std::printf("  1,000,000 datagrams in %u sessions; the last session's server dropped %llu for the check, %llu malformed\n",
        sessions, static_cast<unsigned long long>(server_stats.GetDropped(NetDrop::Check)), static_cast<unsigned long long>(server_stats.GetDropped(NetDrop::Malformed)));
    std::fflush(stdout);

    for (const EndpointStats& stats : { server_stats, client_stats })
    {
        assert(stats.GetDropped(NetDrop::Check) > 0 && stats.GetDropped(NetDrop::Malformed) > 0);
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
    Timed("TestSimulation", TestSimulation);
    Timed("TestSequences", TestSequences);
    Timed("TestHandshake", TestHandshake);
    Timed("TestDenied", TestDenied);
    Timed("TestHostilePackets", TestHostilePackets);
    Timed("TestAcks", TestAcks);
    Timed("TestRefused", TestRefused);
    Timed("TestEnding", TestEnding);
    Timed("TestManyPackets", TestManyPackets);
    Timed("TestReliableMessages", TestReliableMessages);
    Timed("TestUnreliableMessages", TestUnreliableMessages);
    Timed("TestMessageLimits", TestMessageLimits);
    Timed("TestOverSockets", TestOverSockets);
    Timed("TestFuzz", TestFuzz);

    Module::Unregister(Module::GetModule("NetModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("Net tests passed\n");

    return 0;
}
