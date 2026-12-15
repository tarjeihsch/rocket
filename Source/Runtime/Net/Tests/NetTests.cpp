// The asserts are the test, so they must not compile away in a release build.
#undef NDEBUG

#include <assert.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <CommandLine.h>
#include <Jobs/Task.h>
#include <Module.h>
#include <Net.h>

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
        const NetSimSettings settings{ .latency_ms = 50.0f };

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
        const NetSimSettings settings{ .latency_ms = 50.0f, .jitter_ms = 20.0f };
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
        const NetSimSettings settings{ .latency_ms = 1000.0f };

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

static void TestMemoryNetwork()
{
    Net::MemoryNetwork network(3, 4);
    const NetAddress address_a = NetAddress::IPv4(10, 0, 0, 1, 1);
    const NetAddress address_b = NetAddress::IPv4(10, 0, 0, 2, 1);
    const NetDatagramIO a = network.Attach(address_a);
    const NetDatagramIO b = network.Attach(address_b);

    u8 buffer[NET_MAX_DATAGRAM_BYTES];
    NetAddress from;
    assert(b.receive(b.user, from, buffer) == 0);

    assert(a.send(a.user, address_b, Text("one")) && a.send(a.user, address_b, Text("two")));
    assert(network.GetQueued(address_b) == 2);
    assert(Holds(buffer, b.receive(b.user, from, buffer), "one") && from == address_a);
    assert(Holds(buffer, b.receive(b.user, from, buffer), "two"));
    assert(b.receive(b.user, from, buffer) == 0);

    // Nobody there, or a full queue: lost, as UDP loses it.
    assert(a.send(a.user, NetAddress::IPv4(10, 0, 0, 9, 1), Text("lost")) && network.GetLost() == 1);

    for (u32 index = 0; index < 6; ++index)
    {
        assert(a.send(a.user, address_b, Text("fill")));
    }

    assert(network.GetQueued(address_b) == 4 && network.GetLost() == 3);

    // The queue wraps.
    while (b.receive(b.user, from, buffer) > 0)
    {
    }

    for (u32 index = 0; index < 3; ++index)
    {
        assert(a.send(a.user, address_b, Text("again")));
        assert(Holds(buffer, b.receive(b.user, from, buffer), "again"));
    }

    // Too large to send, and larger than the buffer it is received into.
    std::vector<u8> large(NET_MAX_DATAGRAM_BYTES + 1);
    assert(!a.send(a.user, address_b, large));
    assert(b.send(b.user, address_a, std::span<const u8>(large.data(), 100)) && b.send(b.user, address_a, Text("fits")));
    u8 small[16];
    assert(Holds(small, a.receive(a.user, from, small), "fits") && network.GetLost() == 4);
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("NetModule"));

    TestAddresses();
    TestSplitHostPort();
    TestSocketIPv4();
    TestSocketDualStack();
    TestPortUnreachable();
    TestOversized();
    TestSocketIO();
    TestResolve();
    TestSimulator();
    TestMemoryNetwork();

    Module::Unregister(Module::GetModule("NetModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    std::printf("Net tests passed\n");

    return 0;
}
