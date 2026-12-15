#pragma once

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include <Archive.h>
#include <CoreTypes.h>
#include <NetMacros.h>

using ConnectionId = u32;

enum class NetFamily : u8
{
    None,
    IPv4,
    IPv6,
};

struct NetAddress
{
    std::array<u8, 16> bytes{};
    NetFamily family = NetFamily::None;
    u32 scope = 0;
    u16 port = 0;

    static NetAddress IPv4(u8 a, u8 b, u8 c, u8 d, u16 port);
    static NetAddress IPv6(const std::array<u8, 16>& bytes, u16 port, u32 scope = 0);
    static NetAddress Loopback(NetFamily family, u16 port);

    static bool Parse(std::string_view text, NetAddress& out, u16 default_port = 0);

    bool IsValid() const;
    u64 GetHash() const;
    std::string ToString() const;

    bool operator==(const NetAddress&) const = default;
};

struct NetDatagramIO
{
    void* user = nullptr;
    bool (*send)(void* user, const NetAddress& to, std::span<const u8> bytes) = nullptr;
    u32 (*receive)(void* user, NetAddress& from, std::span<u8> buffer) = nullptr;
};

// Reliable messages arrive once, and the ordered ones in the order sent, after every message
// sent before them. An unreliable message arrives at most once.
enum class Delivery : u8
{
    ReliableOrdered,
    ReliableUnordered,
    Unreliable,
};

enum class ConnectionState : u8
{
    Disconnected,
    Resolving,
    Connecting,
    Connected,
};

enum class DisconnectReason : u8
{
    None,

    // This side called Disconnect.
    Requested,

    // The other side disconnected.
    Remote,

    // Nothing received for the timeout, or the handshake not answered within connect_timeout.
    Timeout,

    // The resolution of the address failed.
    ResolveFailed,

    // The two ends differ in protocol or in Net's own version.
    VersionMismatch,

    // The server has no free slot.
    Full,

    // The connection cannot go on, such as when its reliable messages fill their window.
    Broken,
};

// The network conditions an endpoint puts on what it sends. Nothing in Dist.
struct NetSimulationSettings
{
    // Added to every datagram sent, so a round trip between two endpoints that both simulate
    // takes twice this.
    float latency_ms = 0.0f;

    // Up to this much more or less than the latency, which reorders datagrams.
    float jitter_ms = 0.0f;

    float loss = 0.0f;

    float duplicate = 0.0f;

    bool IsActive() const
    {
        return latency_ms > 0.0f || jitter_ms > 0.0f || loss > 0.0f || duplicate > 0.0f;
    }
};

struct EndpointSettings
{
    // The application's protocol and version. Both ends must match.
    u64 protocol = 0;

    // 1 for a client.
    u32 max_connections = 1;

    u32 max_packet_bytes = NET_MAX_PACKET_BYTES;

    // Seconds without a packet before a connection ends.
    float timeout = 10.0f;

    float connect_timeout = 5.0f;

    // Seconds without sending before an empty packet goes out.
    float keepalive = 0.1f;

    // The conditions to simulate. Unset, the net_sim_ variables say.
    std::optional<NetSimulationSettings> simulate;
};

struct ConnectionStats
{
    // Smoothed round-trip time and its variation, in seconds.
    float rtt = 0.0f;
    float jitter = 0.0f;

    // The fraction of the last 256 packets sent whose fate is known that were lost.
    float loss = 0.0f;

    // Over the last whole second, with 28 bytes of IP and UDP header for each packet.
    float kbps_in = 0.0f;
    float kbps_out = 0.0f;

    u64 packets_in = 0;
    u64 packets_out = 0;
    u64 packets_acked = 0;
    u64 packets_lost = 0;

    // Received again, or older than the 256 sequences remembered.
    u64 packets_duplicate = 0;
    u64 packets_stale = 0;

    u64 messages_in = 0;
    u64 messages_out = 0;
    u64 messages_resent = 0;
    u64 unreliable_dropped = 0;

    // Reliable messages sent and not yet acked, out of NET_MESSAGE_WINDOW.
    u32 reliable_in_flight = 0;
};

enum class NetDrop : u8
{
    // Shorter than a header, or a handshake packet not padded to its size.
    TooShort,
    UnknownType,
    // Failed the integrity check.
    Check,
    // From an address with no connection, in a packet other than a request.
    UnknownAddress,
    // Cannot be read, or not expected in the connection's state.
    Malformed,
    // A handshake request over the rate one address is answered at.
    RateLimited,
    Count,
};

struct EndpointStats
{
    u64 datagrams_in = 0;
    u64 datagrams_out = 0;
    u64 dropped[static_cast<size_t>(NetDrop::Count)] = {};

    u64 GetDropped(NetDrop reason) const
    {
        return dropped[static_cast<size_t>(reason)];
    }
};

// What an endpoint tells the application, called during Receive and Update.
struct NetHandler
{
    void* user = nullptr;

    // A connection is up. Called on a client when the server accepts it, and on a server when
    // the client's first packet arrives.
    void (*connected)(void* user, ConnectionId connection) = nullptr;

    // A connection that connected has ended, or a client's connect failed. The ID may be
    // reused from here on.
    void (*disconnected)(void* user, ConnectionId connection, DisconnectReason reason) = nullptr;

    void (*message)(void* user, ConnectionId connection, std::span<const u8> message) = nullptr;

    // The application's section of an incoming packet. newest is true when the packet is newer
    // than every one received before it. Returning false refuses the packet: it is not acked,
    // so the sender counts it as lost.
    bool (*read)(void* user, ConnectionId connection, u16 sequence, bool newest, ArchiveReader& reader) = nullptr;

    // The application's section of a packet Send builds. The writer's span is what is left of
    // the packet.
    void (*write)(void* user, ConnectionId connection, u16 sequence, ArchiveWriter& writer) = nullptr;

    // Each packet Send sent is reported once, acked or lost, while its connection lasts.
    void (*delivered)(void* user, ConnectionId connection, u16 sequence, bool acked) = nullptr;
};

inline bool NetAddress::IsValid() const
{
    return family != NetFamily::None;
}