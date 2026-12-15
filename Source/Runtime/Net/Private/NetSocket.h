#pragma once

#include <string>
#include <string_view>

#include <Jobs/Task.h>
#include <NetTypes.h>

namespace Net
{
    struct SocketSettings
    {
        // 0 for a port the system picks.
        u16 port = 0;

        // The receive and send buffers, 0 for the system's.
        u32 buffer_bytes = 0;

        // Otherwise dual-stack IPv6 where the system has it, which reaches IPv4 too.
        bool ipv4_only = false;
    };

    // A non-blocking UDP socket.
    class Socket
    {
    public:
        Socket() = default;
        ~Socket();

        Socket(const Socket&) = delete;
        Socket& operator=(const Socket&) = delete;

        bool Open(const SocketSettings& settings);
        void Close();

        bool IsOpen() const
        {
            return handle != InvalidHandle;
        }

        // IPv6 for a dual-stack socket.
        NetFamily GetFamily() const
        {
            return family;
        }

        u16 GetPort() const
        {
            return port;
        }

        bool Send(const NetAddress& to, std::span<const u8> bytes);

        // The next datagram waiting, or 0 when none is. One larger than the buffer, or empty,
        // is dropped and the next one read.
        u32 Receive(NetAddress& from, std::span<u8> buffer);

        NetDatagramIO GetIO();

    private:
        static constexpr u64 InvalidHandle = ~0ull;

        u64 handle = InvalidHandle;
        NetFamily family = NetFamily::None;
        u16 port = 0;
    };

    // Splits "host", "host:port", "[ipv6]:port" or a bare IPv6 address into its host and port.
    // The port is the default when the text has none. False when the host is empty, or the
    // text has a port that is not 1 to 65535.
    bool SplitHostPort(std::string_view text, u16 default_port, std::string_view& host, u16& port);

    // Resolves a name or a numeric address on a worker, and returns on the main lane. An
    // invalid address when it does not resolve.
    Task<NetAddress> Resolve(std::string text, u16 default_port, bool ipv4_only);
}
