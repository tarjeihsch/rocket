#pragma once

#include <memory>
#include <string_view>

#include <NetTypes.h>

namespace Net
{
    struct EndpointState;

    // One end of the connections a process has: a server that listens and accepts up to
    // max_connections, or a client with one connection to a server. The application drives
    // it: Receive reads what arrived, Update keeps connections alive and times them out, and
    // Send builds and sends one packet to a connection. now is in seconds from any monotonic
    // clock. Everything happens on one thread, and memory is allocated only when an endpoint
    // is created and when a client connects to a name.
    class Endpoint
    {
    public:
        Endpoint(const EndpointSettings& settings, const NetHandler& handler);
        ~Endpoint();

        bool Listen(u16 port);

        void Connect(std::string_view address, u16 default_port = 0);
        void Connect(const NetAddress& address);
        void Disconnect(ConnectionId connection, DisconnectReason reason = DisconnectReason::Requested);

        void Receive(double now);
        void Update(double now);
        void Send(ConnectionId connection, double now);

        // Queues the message for the connection's next packets. False when it was not queued: the
        // connection is not up, the message is longer than NET_MAX_MESSAGE_BYTES, or an
        // unreliable one finds the queue for the next packet full. A reliable message that finds
        // NET_MESSAGE_WINDOW in flight ends the connection as Broken.
        bool QueueMessage(ConnectionId connection, Delivery delivery, std::span<const u8> message);

        ConnectionState GetState(ConnectionId connection) const;
        ConnectionStats GetStats(ConnectionId connection) const;
        NetAddress GetAddress(ConnectionId connection) const;
        EndpointStats GetEndpointStats() const;
        u16 GetPort() const;

    private:
        std::unique_ptr<EndpointState> state;
    };
}
