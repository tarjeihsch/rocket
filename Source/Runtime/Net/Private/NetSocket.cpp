#if RK_PLATFORM_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>

// mstcpip.h only declares it for some targets.
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
#elif RK_PLATFORM_LINUX
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "NetSocket.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <Hash.h>
#include <Log.h>
#include <Stats.h>

DECLARE_STAT_GROUP_EXTERN(Net);
DECLARE_COUNTER_STAT(DatagramsSent, "Datagrams Sent", Net);
DECLARE_COUNTER_STAT(DatagramsReceived, "Datagrams Received", Net);
DECLARE_COUNTER_STAT(DatagramsDropped, "Datagrams Dropped", Net);
DECLARE_COUNTER_STAT(BytesSent, "Bytes Sent", Net);
DECLARE_COUNTER_STAT(BytesReceived, "Bytes Received", Net);

#if RK_PLATFORM_WINDOWS
using SocketHandle = SOCKET;
static constexpr SocketHandle NoSocket = INVALID_SOCKET;

static int LastError()
{
    return WSAGetLastError();
}

static void CloseSocket(SocketHandle socket)
{
    closesocket(socket);
}
#elif RK_PLATFORM_LINUX
using SocketHandle = int;
static constexpr SocketHandle NoSocket = -1;

static int LastError()
{
    return errno;
}

static void CloseSocket(SocketHandle socket)
{
    close(socket);
}
#endif

static constexpr u8 MappedPrefix[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };

static NetAddress FromSockaddr(const sockaddr_storage& storage)
{
    NetAddress address;

    if (storage.ss_family == AF_INET)
    {
        const sockaddr_in& in = reinterpret_cast<const sockaddr_in&>(storage);
        address.family = NetFamily::IPv4;
        address.port = ntohs(in.sin_port);
        std::memcpy(address.bytes.data(), &in.sin_addr, 4);
    }
    else if (storage.ss_family == AF_INET6)
    {
        const sockaddr_in6& in6 = reinterpret_cast<const sockaddr_in6&>(storage);
        u8 bytes[16];
        std::memcpy(bytes, &in6.sin6_addr, 16);
        address.port = ntohs(in6.sin6_port);

        if (std::memcmp(bytes, MappedPrefix, sizeof(MappedPrefix)) == 0)
        {
            address.family = NetFamily::IPv4;
            std::memcpy(address.bytes.data(), bytes + 12, 4);
        }
        else
        {
            address.family = NetFamily::IPv6;
            std::memcpy(address.bytes.data(), bytes, 16);
            address.scope = in6.sin6_scope_id;
        }
    }

    return address;
}

// The address as a socket of the family takes it: an IPv4 address mapped into IPv6 for a
// dual-stack socket. 0 when the socket cannot reach it.
static socklen_t ToSockaddr(const NetAddress& address, NetFamily family, sockaddr_storage& storage)
{
    std::memset(&storage, 0, sizeof(storage));

    if (family == NetFamily::IPv4 && address.family == NetFamily::IPv4)
    {
        sockaddr_in& in = reinterpret_cast<sockaddr_in&>(storage);
        in.sin_family = AF_INET;
        in.sin_port = htons(address.port);
        std::memcpy(&in.sin_addr, address.bytes.data(), 4);

        return sizeof(sockaddr_in);
    }

    if (family == NetFamily::IPv6 && address.IsValid())
    {
        sockaddr_in6& in6 = reinterpret_cast<sockaddr_in6&>(storage);
        in6.sin6_family = AF_INET6;
        in6.sin6_port = htons(address.port);

        if (address.family == NetFamily::IPv4)
        {
            u8 bytes[16];
            std::memcpy(bytes, MappedPrefix, sizeof(MappedPrefix));
            std::memcpy(bytes + 12, address.bytes.data(), 4);
            std::memcpy(&in6.sin6_addr, bytes, 16);
        }
        else
        {
            std::memcpy(&in6.sin6_addr, address.bytes.data(), 16);
            in6.sin6_scope_id = address.scope;
        }

        return sizeof(sockaddr_in6);
    }

    return 0;
}

NetAddress NetAddress::IPv4(u8 a, u8 b, u8 c, u8 d, u16 port)
{
    NetAddress address;
    address.family = NetFamily::IPv4;
    address.port = port;
    address.bytes = { a, b, c, d };

    return address;
}

NetAddress NetAddress::IPv6(const std::array<u8, 16>& bytes, u16 port, u32 scope)
{
    NetAddress address;
    address.family = NetFamily::IPv6;
    address.port = port;
    address.bytes = bytes;
    address.scope = scope;

    return address;
}

NetAddress NetAddress::Loopback(NetFamily family, u16 port)
{
    if (family == NetFamily::IPv6)
    {
        std::array<u8, 16> bytes{};
        bytes[15] = 1;

        return IPv6(bytes, port);
    }

    return IPv4(127, 0, 0, 1, port);
}

bool NetAddress::Parse(std::string_view text, NetAddress& out, u16 default_port)
{
    std::string_view host;
    u16 port = 0;

    if (!Net::SplitHostPort(text, default_port, host, port))
    {
        return false;
    }

    char buffer[INET6_ADDRSTRLEN + 16];

    if (host.size() >= sizeof(buffer))
    {
        return false;
    }

    std::memcpy(buffer, host.data(), host.size());
    buffer[host.size()] = 0;

    u32 scope = 0;
    char* percent = std::strchr(buffer, '%');

    if (percent != nullptr)
    {
        if (percent[1] == 0)
        {
            return false;
        }

        for (const char* digit = percent + 1; *digit != 0; ++digit)
        {
            if (*digit < '0' || *digit > '9' || scope > 100000000)
            {
                return false;
            }

            scope = scope * 10 + static_cast<u32>(*digit - '0');
        }

        *percent = 0;
    }

    in_addr v4;

    if (percent == nullptr && inet_pton(AF_INET, buffer, &v4) == 1)
    {
        out = {};
        out.family = NetFamily::IPv4;
        out.port = port;
        std::memcpy(out.bytes.data(), &v4, 4);

        return true;
    }

    in6_addr v6;

    if (inet_pton(AF_INET6, buffer, &v6) == 1)
    {
        sockaddr_storage storage{};
        sockaddr_in6& in6 = reinterpret_cast<sockaddr_in6&>(storage);
        in6.sin6_family = AF_INET6;
        in6.sin6_port = htons(port);
        in6.sin6_addr = v6;
        in6.sin6_scope_id = scope;
        out = FromSockaddr(storage);

        return true;
    }

    return false;
}

u64 NetAddress::GetHash() const
{
    u8 key[23];
    key[0] = static_cast<u8>(family);
    std::memcpy(key + 1, &port, 2);
    std::memcpy(key + 3, &scope, 4);
    std::memcpy(key + 7, bytes.data(), 16);

    return HashBytes(std::span<const u8>(key, sizeof(key)));
}

std::string NetAddress::ToString() const
{
    char host[INET6_ADDRSTRLEN] = {};
    char text[INET6_ADDRSTRLEN + 32];

    if (family == NetFamily::IPv4)
    {
        inet_ntop(AF_INET, bytes.data(), host, sizeof(host));
        std::snprintf(text, sizeof(text), "%s:%u", host, static_cast<u32>(port));
    }
    else if (family == NetFamily::IPv6)
    {
        inet_ntop(AF_INET6, bytes.data(), host, sizeof(host));

        if (scope != 0)
        {
            std::snprintf(text, sizeof(text), "[%s%%%u]:%u", host, scope, static_cast<u32>(port));
        }
        else
        {
            std::snprintf(text, sizeof(text), "[%s]:%u", host, static_cast<u32>(port));
        }
    }
    else
    {
        return "none";
    }

    return text;
}

static SocketHandle OpenSocket(NetFamily family, const Net::SocketSettings& settings, int& error)
{
    const int domain = family == NetFamily::IPv6 ? AF_INET6 : AF_INET;
#if RK_PLATFORM_WINDOWS
    const SocketHandle handle = socket(domain, SOCK_DGRAM, IPPROTO_UDP);
#elif RK_PLATFORM_LINUX
    const SocketHandle handle = socket(domain, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_UDP);
#endif

    if (handle == NoSocket)
    {
        error = LastError();
        return NoSocket;
    }

    bool ok = true;

    if (family == NetFamily::IPv6)
    {
        const int v6_only = 0;
        ok = setsockopt(handle, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6_only), sizeof(v6_only)) == 0;
    }

#if RK_PLATFORM_WINDOWS
    u_long non_blocking = 1;
    ok = ok && ioctlsocket(handle, FIONBIO, &non_blocking) == 0;

    // Otherwise an ICMP port unreachable, from a peer that has gone, makes the next recvfrom fail.
    BOOL report_reset = FALSE;
    DWORD returned = 0;
    WSAIoctl(handle, SIO_UDP_CONNRESET, &report_reset, sizeof(report_reset), nullptr, 0, &returned, nullptr, nullptr);
#elif RK_PLATFORM_LINUX
    const int flags = fcntl(handle, F_GETFL, 0);
    ok = ok && flags != -1 && fcntl(handle, F_SETFL, flags | O_NONBLOCK) == 0;
#endif

    if (ok && settings.buffer_bytes > 0)
    {
        const int bytes = static_cast<int>(settings.buffer_bytes);
        setsockopt(handle, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bytes), sizeof(bytes));
        setsockopt(handle, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bytes), sizeof(bytes));
    }

    if (ok)
    {
        sockaddr_storage any{};
        socklen_t length;

        if (family == NetFamily::IPv6)
        {
            sockaddr_in6& in6 = reinterpret_cast<sockaddr_in6&>(any);
            in6.sin6_family = AF_INET6;
            in6.sin6_port = htons(settings.port);
            in6.sin6_addr = in6addr_any;
            length = sizeof(sockaddr_in6);
        }
        else
        {
            sockaddr_in& in = reinterpret_cast<sockaddr_in&>(any);
            in.sin_family = AF_INET;
            in.sin_port = htons(settings.port);
            in.sin_addr.s_addr = htonl(INADDR_ANY);
            length = sizeof(sockaddr_in);
        }

        ok = bind(handle, reinterpret_cast<const sockaddr*>(&any), length) == 0;
    }

    if (!ok)
    {
        error = LastError();
        CloseSocket(handle);
        return NoSocket;
    }

    return handle;
}

Net::Socket::~Socket()
{
    Close();
}

bool Net::Socket::Open(const SocketSettings& settings)
{
    Close();

    int error = 0;
    NetFamily opened = NetFamily::IPv6;
    SocketHandle socket = settings.ipv4_only ? NoSocket : OpenSocket(NetFamily::IPv6, settings, error);

    if (socket == NoSocket)
    {
        opened = NetFamily::IPv4;
        socket = OpenSocket(NetFamily::IPv4, settings, error);
    }

    if (socket == NoSocket)
    {
        Log::Error("[Net] Could not open a UDP socket on port %u: error %d\n", static_cast<u32>(settings.port), error);
        return false;
    }

    sockaddr_storage bound{};
    socklen_t length = sizeof(bound);
    getsockname(socket, reinterpret_cast<sockaddr*>(&bound), &length);

    handle = static_cast<u64>(socket);
    family = opened;
    port = FromSockaddr(bound).port;

    return true;
}

void Net::Socket::Close()
{
    if (IsOpen())
    {
        CloseSocket(static_cast<SocketHandle>(handle));
    }

    handle = InvalidHandle;
    family = NetFamily::None;
    port = 0;
}

bool Net::Socket::Send(const NetAddress& to, std::span<const u8> bytes)
{
    sockaddr_storage address;
    const socklen_t length = IsOpen() ? ToSockaddr(to, family, address) : 0;

    if (length == 0 || bytes.size() > NET_MAX_DATAGRAM_BYTES)
    {
        ADD_COUNTER_STAT(DatagramsDropped, 1);
        return false;
    }

    const auto sent = sendto(static_cast<SocketHandle>(handle), reinterpret_cast<const char*>(bytes.data()), static_cast<int>(bytes.size()), 0, reinterpret_cast<const sockaddr*>(&address), length);

    if (sent < 0 || static_cast<size_t>(sent) != bytes.size())
    {
        ADD_COUNTER_STAT(DatagramsDropped, 1);
        return false;
    }

    ADD_COUNTER_STAT(DatagramsSent, 1);
    ADD_COUNTER_STAT(BytesSent, bytes.size());

    return true;
}

u32 Net::Socket::Receive(NetAddress& from, std::span<u8> buffer)
{
    if (!IsOpen() || buffer.empty())
    {
        return 0;
    }

    const SocketHandle socket = static_cast<SocketHandle>(handle);

    // Bounded, so a flood of bad datagrams cannot keep the caller here.
    for (u32 attempt = 0; attempt < 256; ++attempt)
    {
        sockaddr_storage address{};
        socklen_t length = sizeof(address);

#if RK_PLATFORM_WINDOWS
        const int received = recvfrom(socket, reinterpret_cast<char*>(buffer.data()), static_cast<int>(buffer.size()), 0, reinterpret_cast<sockaddr*>(&address), &length);

        if (received == SOCKET_ERROR)
        {
            const int error = WSAGetLastError();

            if (error == WSAEMSGSIZE || error == WSAECONNRESET || error == WSAENETRESET)
            {
                ADD_COUNTER_STAT(DatagramsDropped, 1);
                continue;
            }

            return 0;
        }
#elif RK_PLATFORM_LINUX
        const ssize_t received = recvfrom(socket, buffer.data(), buffer.size(), MSG_TRUNC, reinterpret_cast<sockaddr*>(&address), &length);

        if (received < 0)
        {
            if (errno == EINTR || errno == ECONNREFUSED)
            {
                continue;
            }

            return 0;
        }

        if (static_cast<size_t>(received) > buffer.size())
        {
            ADD_COUNTER_STAT(DatagramsDropped, 1);
            continue;
        }
#endif

        from = FromSockaddr(address);

        if (received == 0 || !from.IsValid())
        {
            ADD_COUNTER_STAT(DatagramsDropped, 1);
            continue;
        }

        ADD_COUNTER_STAT(DatagramsReceived, 1);
        ADD_COUNTER_STAT(BytesReceived, received);

        return static_cast<u32>(received);
    }

    return 0;
}

NetDatagramIO Net::Socket::GetIO()
{
    return {
        this,
        [](void* user, const NetAddress& to, std::span<const u8> bytes)
        {
            return static_cast<Socket*>(user)->Send(to, bytes);
        },
        [](void* user, NetAddress& from, std::span<u8> buffer)
        {
            return static_cast<Socket*>(user)->Receive(from, buffer);
        },
    };
}

bool Net::SplitHostPort(std::string_view text, u16 default_port, std::string_view& host, u16& port)
{
    std::string_view port_text;
    bool has_port = false;

    if (!text.empty() && text.front() == '[')
    {
        const size_t close = text.find(']');

        if (close == std::string_view::npos)
        {
            return false;
        }

        host = text.substr(1, close - 1);
        const std::string_view rest = text.substr(close + 1);

        if (!rest.empty())
        {
            if (rest.front() != ':')
            {
                return false;
            }

            port_text = rest.substr(1);
            has_port = true;
        }
    }
    else
    {
        const size_t colon = text.find(':');

        // More than one colon is a bare IPv6 address, which has no port.
        if (colon != std::string_view::npos && text.find(':', colon + 1) == std::string_view::npos)
        {
            host = text.substr(0, colon);
            port_text = text.substr(colon + 1);
            has_port = true;
        }
        else
        {
            host = text;
        }
    }

    if (host.empty())
    {
        return false;
    }

    if (!has_port)
    {
        port = default_port;
        return true;
    }

    if (port_text.empty() || port_text.size() > 5)
    {
        return false;
    }

    u32 value = 0;

    for (const char digit : port_text)
    {
        if (digit < '0' || digit > '9')
        {
            return false;
        }

        value = value * 10 + static_cast<u32>(digit - '0');
    }

    if (value == 0 || value > 65535)
    {
        return false;
    }

    port = static_cast<u16>(value);

    return true;
}

Task<NetAddress> Net::Resolve(std::string text, u16 default_port, bool ipv4_only)
{
    co_await JobHop(JobLane::Worker);

    NetAddress result;
    std::string_view host;
    u16 port = 0;

    if (NetAddress::Parse(text, result, default_port))
    {
        if (ipv4_only && result.family != NetFamily::IPv4)
        {
            result = {};
        }
    }
    else if (SplitHostPort(text, default_port, host, port))
    {
        const std::string name(host);

        addrinfo hints{};
        hints.ai_family = ipv4_only ? AF_INET : AF_UNSPEC;
        hints.ai_socktype = SOCK_DGRAM;
        hints.ai_protocol = IPPROTO_UDP;

        addrinfo* list = nullptr;

        if (getaddrinfo(name.c_str(), nullptr, &hints, &list) == 0)
        {
            for (const addrinfo* entry = list; entry != nullptr; entry = entry->ai_next)
            {
                sockaddr_storage storage{};
                std::memcpy(&storage, entry->ai_addr, Math::Min(static_cast<size_t>(entry->ai_addrlen), sizeof(storage)));
                const NetAddress address = FromSockaddr(storage);

                if (address.IsValid() && (!ipv4_only || address.family == NetFamily::IPv4))
                {
                    result = address;
                    result.port = port;
                    break;
                }
            }

            freeaddrinfo(list);
        }
    }

    co_await JobHop(JobLane::Main);

    co_return result;
}
