#pragma once

#include <array>
#include <span>
#include <string>
#include <string_view>

#include <CoreTypes.h>
#include <NetMacros.h>

enum class NetFamily : u8
{
    None,
    IPv4,
    IPv6,
};

// An IPv4 or IPv6 address with a port. An IPv4 address that a dual-stack socket reports mapped
// into IPv6 is kept as IPv4, so a peer has one address whichever socket reaches it.
struct NetAddress
{
    NetFamily family = NetFamily::None;
    u16 port = 0;

    // In network order, as the address is written. IPv4 takes the first four bytes.
    std::array<u8, 16> bytes{};

    // The interface of an IPv6 link-local address.
    u32 scope = 0;

    static NetAddress IPv4(u8 a, u8 b, u8 c, u8 d, u16 port);
    static NetAddress IPv6(const std::array<u8, 16>& bytes, u16 port, u32 scope = 0);
    static NetAddress Loopback(NetFamily family, u16 port);

    // A numeric address: "1.2.3.4", "1.2.3.4:5", "::1", "[::1]:5" or "[fe80::1%3]:5". The
    // port is the default when the text has none. Names are not resolved here.
    static bool Parse(std::string_view text, NetAddress& out, u16 default_port = 0);

    bool IsValid() const
    {
        return family != NetFamily::None;
    }

    bool operator==(const NetAddress&) const = default;

    u64 GetHash() const;

    // "1.2.3.4:5" or "[::1]:5", for logs and the console.
    std::string ToString() const;
};

// What an endpoint sends and receives datagrams through: a UDP socket, or memory in tests.
// send returns false when the datagram could not be handed on. receive returns the size of
// the next datagram waiting, written into the buffer, or 0 when none is.
struct NetDatagramIO
{
    void* user = nullptr;
    bool (*send)(void* user, const NetAddress& to, std::span<const u8> bytes) = nullptr;
    u32 (*receive)(void* user, NetAddress& from, std::span<u8> buffer) = nullptr;
};
