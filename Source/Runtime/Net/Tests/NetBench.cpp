// Times a server endpoint's work for 32 connections, and a packet sent with 256 reliable
// messages in flight, against section 6 of the Net plan. Allocations are counted by replacing
// the global operator new.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <string_view>
#include <thread>
#include <vector>

#include <CommandLine.h>
#include <Module.h>
#include <Net.h>

#include "NetSocket.h"

static std::atomic<u64> g_allocations = 0;

void* operator new(size_t size)
{
    ++g_allocations;

    if (void* memory = std::malloc(size == 0 ? 1 : size))
    {
        return memory;
    }

    throw std::bad_alloc();
}

void* operator new[](size_t size)
{
    return operator new(size);
}

void* operator new(size_t size, const std::nothrow_t&) noexcept
{
    ++g_allocations;
    return std::malloc(size == 0 ? 1 : size);
}

void* operator new[](size_t size, const std::nothrow_t&) noexcept
{
    return operator new(size, std::nothrow);
}

// GCC cannot see that the operator new above takes its memory from malloc.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, size_t) noexcept { std::free(memory); }
void operator delete[](void* memory, size_t) noexcept { std::free(memory); }

using Clock = std::chrono::steady_clock;

static bool g_check_only = false;

// Measured as the engine is built, so NDEBUG stays as it is and the checks are this, not assert.
static void Require(bool condition, const char* what)
{
    if (!condition)
    {
        std::printf("Failed: %s\n", what);
        std::fflush(stdout);
        std::exit(1);
    }
}

namespace
{
    constexpr u32 Connections = 32;

    // What a game might put in each packet: a snapshot section, and a few messages.
    constexpr u32 SectionBytes = 600;
    constexpr u32 MessageBytes = 32;

    u8 g_section[SectionBytes];

    double Now()
    {
        static const Clock::time_point start = Clock::now();
        return std::chrono::duration<double>(Clock::now() - start).count();
    }

    double Microseconds(Clock::duration duration)
    {
        return std::chrono::duration<double, std::micro>(duration).count();
    }

    double Median(std::vector<double>& samples)
    {
        std::sort(samples.begin(), samples.end());
        return samples[samples.size() / 2];
    }

    struct Side
    {
        std::unique_ptr<Net::Endpoint> endpoint;
        u32 connected = 0;
        u32 disconnected = 0;
        u64 messages = 0;
        bool write_section = true;

        NetHandler Handler()
        {
            NetHandler handler;
            handler.user = this;
            handler.connected = [](void* user, ConnectionId)
            {
                ++static_cast<Side*>(user)->connected;
            };
            handler.disconnected = [](void* user, ConnectionId, DisconnectReason)
            {
                ++static_cast<Side*>(user)->disconnected;
            };
            handler.message = [](void* user, ConnectionId, std::span<const u8>)
            {
                ++static_cast<Side*>(user)->messages;
            };
            handler.write = [](void* user, ConnectionId, u16, ArchiveWriter& writer)
            {
                if (static_cast<Side*>(user)->write_section && writer.GetBitsAvailable() >= SectionBytes * 8)
                {
                    writer.SerializeBytes(g_section, SectionBytes);
                }
            };
            handler.read = [](void*, ConnectionId, u16, bool, ArchiveReader& reader)
            {
                u8 section[SectionBytes];
                reader.SerializeBytes(section, SectionBytes);
                return true;
            };

            return handler;
        }
    };

    EndpointSettings Settings(u32 max_connections)
    {
        EndpointSettings settings;
        settings.protocol = 0x4245;
        settings.max_connections = max_connections;
        settings.timeout = 60.0;

        return settings;
    }

    NetAddress Loopback(u16 port)
    {
        return NetAddress::Loopback(NetFamily::IPv4, port);
    }

    // Waits until the endpoint's socket has had time to take what was sent to it. Spins, as a
    // sleep on Windows lasts a timer tick of up to 15 ms.
    void Settle()
    {
        const Clock::time_point end = Clock::now() + std::chrono::microseconds(200);

        while (Clock::now() < end)
        {
            std::this_thread::yield();
        }
    }

    struct ServerResult
    {
        double server = 0.0;
        double calls = 0.0;
        u64 allocations = 0;
    };

    // Each round, every client sends a packet with the section and a message; then the server,
    // timed, receives all 32, updates and sends a packet to each, with the section and a message.
    ServerResult BenchServer(u32 rounds)
    {
        Side server;
        server.endpoint = std::make_unique<Net::Endpoint>(Settings(Connections), server.Handler());
        Require(server.endpoint->Listen(0), "server.endpoint->Listen(0)");
        const NetAddress server_address = Loopback(server.endpoint->GetPort());

        std::vector<Side> clients(Connections);

        for (Side& client : clients)
        {
            client.endpoint = std::make_unique<Net::Endpoint>(Settings(1), client.Handler());
            client.endpoint->Connect(server_address);
        }

        const double connect_end = Now() + 5.0;

        while (server.connected < Connections && Now() < connect_end)
        {
            for (Side& client : clients)
            {
                client.endpoint->Receive(Now());
                client.endpoint->Update(Now());
            }

            server.endpoint->Receive(Now());
            server.endpoint->Update(Now());
        }

        Require(server.connected == Connections, "server.connected == Connections");

        u8 message[MessageBytes] = {};
        std::vector<double> samples;
        samples.reserve(rounds);
        const u32 warmup = rounds / 10;
        u64 allocations = 0;

        for (u32 round = 0; round < warmup + rounds; ++round)
        {
            for (Side& client : clients)
            {
                client.endpoint->QueueMessage(0, Delivery::ReliableOrdered, message);
                client.endpoint->Send(0, Now());
            }

            Settle();

            const u64 allocations_before = g_allocations.load();
            const Clock::time_point start = Clock::now();
            const double now = Now();
            server.endpoint->Receive(now);
            server.endpoint->Update(now);

            for (ConnectionId id = 0; id < Connections; ++id)
            {
                server.endpoint->QueueMessage(id, Delivery::ReliableOrdered, message);
                server.endpoint->Send(id, now);
            }

            const Clock::duration took = Clock::now() - start;

            if (round >= warmup)
            {
                samples.push_back(Microseconds(took));
                allocations += g_allocations.load() - allocations_before;
            }

            Settle();

            for (Side& client : clients)
            {
                client.endpoint->Receive(Now());
                client.endpoint->Update(Now());
            }
        }

        Require(server.disconnected == 0 && server.messages >= static_cast<u64>(rounds) * Connections, "server.disconnected == 0 && server.messages >= static_cast<u64>(rounds) * Connections");

        ServerResult result;
        result.server = Median(samples);
        result.allocations = allocations;

        return result;
    }

    // The same socket calls as a server round, on raw sockets: 32 datagrams of each size read,
    // and 32 sent.
    double BenchCalls(u32 rounds, u32 in_bytes, u32 out_bytes)
    {
        Net::Socket server;
        Net::Socket client;
        Require(server.Open({ .buffer_bytes = 4u << 20 }), "server.Open({ .buffer_bytes = 4u << 20 })");
        Require(client.Open({ .buffer_bytes = 4u << 20 }), "client.Open({ .buffer_bytes = 4u << 20 })");
        const NetAddress server_address = Loopback(server.GetPort());
        const NetAddress client_address = Loopback(client.GetPort());

        std::vector<u8> in(in_bytes, 1);
        std::vector<u8> out(out_bytes, 2);
        u8 buffer[NET_MAX_DATAGRAM_BYTES];
        NetAddress from;
        std::vector<double> samples;

        for (u32 round = 0; round < rounds; ++round)
        {
            for (u32 index = 0; index < Connections; ++index)
            {
                client.Send(server_address, in);
            }

            Settle();

            const Clock::time_point start = Clock::now();
            u32 received = 0;

            while (server.Receive(from, buffer) > 0)
            {
                ++received;
            }

            for (u32 index = 0; index < Connections; ++index)
            {
                server.Send(client_address, out);
            }

            samples.push_back(Microseconds(Clock::now() - start));
            Require(received == Connections, "received == Connections");
            Settle();

            while (client.Receive(from, buffer) > 0)
            {
            }
        }

        return Median(samples);
    }

    struct ResendResult
    {
        double send = 0.0;
        double call = 0.0;
        u64 allocations = 0;
    };

    // A client with 256 reliable messages in flight that are never acked, as when the other side
    // has gone quiet, sends packets 11 ms apart on its clock, so the messages come due again
    // every few packets.
    ResendResult BenchResends(u32 sends)
    {
        Side server;
        server.endpoint = std::make_unique<Net::Endpoint>(Settings(1), server.Handler());
        Require(server.endpoint->Listen(0), "server.endpoint->Listen(0)");

        Side client;
        client.write_section = false;
        client.endpoint = std::make_unique<Net::Endpoint>(Settings(1), client.Handler());
        client.endpoint->Connect(Loopback(server.endpoint->GetPort()));

        const double connect_end = Now() + 5.0;

        while ((client.connected == 0 || server.connected == 0) && Now() < connect_end)
        {
            client.endpoint->Receive(Now());
            client.endpoint->Update(Now());
            server.endpoint->Receive(Now());
            server.endpoint->Update(Now());
        }

        Require(client.connected == 1, "client.connected == 1");

        u8 message[MessageBytes] = {};

        for (u32 index = 0; index < NET_MESSAGE_WINDOW; ++index)
        {
            Require(client.endpoint->QueueMessage(0, Delivery::ReliableOrdered, message), "client.endpoint->QueueMessage(0, Delivery::ReliableOrdered, message)");
        }

        std::vector<double> samples;
        samples.reserve(sends);
        const double start_time = Now();
        u64 allocations = 0;

        for (u32 index = 0; index < sends; ++index)
        {
            const u64 allocations_before = g_allocations.load();
            const Clock::time_point start = Clock::now();
            client.endpoint->Send(0, start_time + index * 0.011);
            samples.push_back(Microseconds(Clock::now() - start));
            allocations += g_allocations.load() - allocations_before;
        }

        Require(client.endpoint->GetStats(0).reliable_in_flight == NET_MESSAGE_WINDOW, "client.endpoint->GetStats(0).reliable_in_flight == NET_MESSAGE_WINDOW");

        // The same datagram size through a raw socket.
        Net::Socket raw;
        Require(raw.Open({}), "raw.Open({})");
        const NetAddress to = Loopback(server.endpoint->GetPort());
        const std::vector<u8> datagram(NET_MAX_PACKET_BYTES, 3);
        std::vector<double> calls;

        for (u32 index = 0; index < sends; ++index)
        {
            const Clock::time_point start = Clock::now();
            raw.Send(to, datagram);
            calls.push_back(Microseconds(Clock::now() - start));
        }

        const ConnectionStats stats = client.endpoint->GetStats(0);
        Require(stats.messages_resent > 0, "stats.messages_resent > 0");

        ResendResult result;
        result.send = Median(samples);
        result.call = Median(calls);
        result.allocations = allocations;

        return result;
    }
}

int main(int argc, char** argv)
{
    g_check_only = argc > 1 && std::string_view(argv[1]) == "--check";
    CommandLine::Init(argc, argv);

    Module::Register(Module::GetModule("CoreModule"));
    Module::Register(Module::GetModule("NetModule"));

    const u32 rounds = g_check_only ? 200 : 5000;
    const ServerResult server = BenchServer(rounds);
    const ResendResult resends = BenchResends(g_check_only ? 500 : 20000);

    // A client's packet: the header, a message and the section; the server's the same.
    const u32 packet_bytes = 4 + 10 + 3 + MessageBytes + SectionBytes;
    const double calls = BenchCalls(rounds, packet_bytes, packet_bytes);

    if (!g_check_only)
    {
        std::printf("Server, %u connections, a %u-byte packet each way with a reliable message:\n", Connections, packet_bytes);
        std::printf("  receive, update and send: %.1f us, of which the socket calls take about %.1f us, leaving %.1f us (target 200 us)\n",
            server.server, calls, server.server - calls);
        std::printf("  allocations: %llu over %u rounds\n", static_cast<unsigned long long>(server.allocations), rounds);
        std::printf("One connection, 256 reliable messages in flight:\n");
        std::printf("  send: %.2f us, of which the socket call takes about %.2f us, leaving %.2f us (target 10 us)\n",
            resends.send, resends.call, resends.send - resends.call);
        std::printf("  allocations: %llu\n", static_cast<unsigned long long>(resends.allocations));
    }

    Module::Unregister(Module::GetModule("NetModule"));
    Module::Unregister(Module::GetModule("CoreModule"));

    if (server.allocations != 0 || resends.allocations != 0)
    {
        std::printf("Allocations in the steady state: %llu in the server rounds, %llu in the sends\n", static_cast<unsigned long long>(server.allocations), static_cast<unsigned long long>(resends.allocations));
        return 1;
    }

    std::printf("Net bench passed\n");

    return 0;
}
