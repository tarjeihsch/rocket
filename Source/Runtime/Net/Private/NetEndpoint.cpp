#include <Net.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <random>
#include <string>

#include <Assertion.h>
#include <Hash.h>
#include <Jobs/Task.h>
#include <Log.h>
#include <Stats.h>

#include "NetConnection.h"
#include "NetSimulation.h"
#include "NetSocket.h"

DECLARE_STAT_GROUP_EXTERN(Net);
DECLARE_COUNTER_STAT(PacketsAcked, "Packets Acked", Net);
DECLARE_COUNTER_STAT(PacketsLost, "Packets Lost", Net);
DECLARE_COUNTER_STAT(PacketsDropped, "Packets Dropped", Net);

namespace
{
    // A server answers this many handshake packets from one address each second.
    constexpr u32 HandshakesPerSecond = 10;
    constexpr double HandshakeResend = 0.1;
    constexpr u32 DisconnectCopies = 3;
    constexpr u32 ReceivesPerCall = 4096;
    constexpr u32 ServerSocketBuffer = 4 << 20;

    struct Resolution
    {
        bool done = false;
        NetAddress address;
    };

    Task<void> ResolveInto(std::shared_ptr<Resolution> resolution, std::string text, u16 default_port, bool ipv4_only)
    {
        resolution->address = co_await Net::Resolve(std::move(text), default_port, ipv4_only);
        resolution->done = true;
    }

    struct RateEntry
    {
        NetAddress address;
        double start = -1.0e9;
        u32 count = 0;
    };
}

struct Net::EndpointState
{
    EndpointSettings settings;
    NetHandler handler;
    NetDatagramIO io;
    Socket socket;
    Simulation simulator;

    bool listening = false;
    bool client = false;

    std::vector<Connection> connections;
    std::vector<Messages> messages;
    std::array<RateEntry, 256> rates;
    EndpointStats stats;

    std::mt19937_64 random;
    u64 secret = 0;
    std::shared_ptr<Resolution> resolution;

    alignas(8) u8 receive_buffer[NET_MAX_DATAGRAM_BYTES];
    alignas(8) u8 send_buffer[NET_MAX_DATAGRAM_BYTES];

    EndpointState(const EndpointSettings& settings, const NetHandler& handler)
        : settings(settings)
        , handler(handler)
        , simulator(std::random_device{}() | static_cast<u64>(std::random_device{}()) << 32)
    {
        ensure(settings.max_connections >= 1);
        ensure(settings.max_packet_bytes >= 64 && settings.max_packet_bytes <= NET_MAX_PACKET_BYTES);
        this->settings.max_connections = settings.max_connections >= 1 ? settings.max_connections : 1;
        this->settings.max_packet_bytes = std::clamp<u32>(settings.max_packet_bytes, 64, NET_MAX_PACKET_BYTES);

        std::random_device device;
        random.seed(static_cast<u64>(device()) << 32 ^ device() ^ static_cast<u64>(std::chrono::steady_clock::now().time_since_epoch().count()));
        secret = random();

        connections.resize(this->settings.max_connections);
        messages.resize(this->settings.max_connections);
    }

    NetSimulationSettings GetSimSettings() const
    {
#if defined(RK_DIST)
        return {};
#else
        return settings.simulate ? *settings.simulate : Net::GetSimSettings();
#endif
    }

    void Drop(NetDrop reason)
    {
        ++stats.dropped[static_cast<size_t>(reason)];
        ADD_COUNTER_STAT(PacketsDropped, 1);
    }

    bool SendDatagram(const NetAddress& to, std::span<const u8> bytes, double now)
    {
        ++stats.datagrams_out;

        return simulator.Send(io, to, bytes, now, GetSimSettings());
    }

    std::span<u8> Body(u32 packet_bytes)
    {
        return { send_buffer + CheckBytes, packet_bytes - CheckBytes };
    }

    // Seals what the writer wrote into send_buffer with its check, padded with zeros to the
    // size given, and sends it. Returns the bytes sent, 0 when nothing was.
    u32 Seal(ArchiveWriter& writer, const NetAddress& to, u64 seed, double now, u32 pad_to = 0)
    {
        if (writer.IsError())
        {
            return 0;
        }

        u32 size = CheckBytes + static_cast<u32>(writer.Finish().size());

        if (pad_to > size)
        {
            std::memset(send_buffer + size, 0, pad_to - size);
            size = pad_to;
        }

        StoreCheck(send_buffer, ComputeCheck(std::span<const u8>(send_buffer + CheckBytes, size - CheckBytes), seed));
        SendDatagram(to, std::span<const u8>(send_buffer, size), now);

        return size;
    }

    u64 DeriveServerSalt(const NetAddress& address, u64 client_salt) const
    {
        u8 key[16];
        const u64 mixed = secret ^ address.GetHash();
        std::memcpy(key, &mixed, 8);
        std::memcpy(key + 8, &client_salt, 8);

        return HashBytes(std::span<const u8>(key, sizeof(key)), secret);
    }

    bool AllowHandshake(const NetAddress& address, double now)
    {
        RateEntry& entry = rates[address.GetHash() % rates.size()];

        if (!(entry.address == address) || now - entry.start >= 1.0)
        {
            entry = { address, now, 0 };
        }

        return entry.count++ < HandshakesPerSecond;
    }

    i32 Find(const NetAddress& address) const
    {
        for (u32 index = 0; index < connections.size(); ++index)
        {
            if (connections[index].state != ConnectionState::Disconnected && connections[index].address == address)
            {
                return static_cast<i32>(index);
            }
        }

        return -1;
    }

    i32 FindFree() const
    {
        for (u32 index = 0; index < connections.size(); ++index)
        {
            if (connections[index].state == ConnectionState::Disconnected)
            {
                return static_cast<i32>(index);
            }
        }

        return -1;
    }

    // The other side has the session key, so a Disconnect reaches it.
    bool KnowsSession(const Connection& connection) const
    {
        if (connection.state == ConnectionState::Connected)
        {
            return true;
        }

        return connection.state == ConnectionState::Connecting && (client ? connection.challenged : true);
    }

    void SendSimple(PacketType type, const Connection& connection, double now)
    {
        ArchiveWriter writer(Body(settings.max_packet_bytes));
        writer.WriteBits(static_cast<u32>(type), TypeBits);
        Seal(writer, connection.address, connection.session_key, now);
    }

    void SendRequest(Connection& connection, double now)
    {
        ArchiveWriter writer(Body(NET_MAX_PACKET_BYTES));

        if (!connection.challenged)
        {
            writer.WriteBits(static_cast<u32>(PacketType::ConnectionRequest), TypeBits);
            writer.WriteBits(Version, 16);
            writer.WriteBits64(settings.protocol, 64);
            writer.WriteBits64(connection.client_salt, 64);
        }
        else
        {
            writer.WriteBits(static_cast<u32>(PacketType::ChallengeResponse), TypeBits);
            writer.WriteBits64(connection.client_salt, 64);
            writer.WriteBits64(connection.server_salt, 64);
        }

        // Padded, so a server never answers with more than it was sent.
        Seal(writer, connection.address, HandshakeSeed, now, NET_MAX_PACKET_BYTES);
        connection.last_handshake = now;
    }

    void SendDenied(const NetAddress& to, u64 client_salt, DisconnectReason reason, double now)
    {
        ArchiveWriter writer(Body(settings.max_packet_bytes));
        writer.WriteBits(static_cast<u32>(PacketType::Denied), TypeBits);
        writer.WriteBits64(client_salt, 64);
        writer.WriteBits(static_cast<u32>(reason), 4);
        Seal(writer, to, HandshakeSeed, now);
    }

    void SendDisconnect(Connection& connection, double now, bool simulate)
    {
        ArchiveWriter writer(Body(settings.max_packet_bytes));
        writer.WriteBits(static_cast<u32>(PacketType::Disconnect), TypeBits);

        if (simulate)
        {
            for (u32 copy = 0; copy < DisconnectCopies; ++copy)
            {
                Seal(writer, connection.address, connection.session_key, now);
            }

            return;
        }

        const u32 size = CheckBytes + static_cast<u32>(writer.Finish().size());
        StoreCheck(send_buffer, ComputeCheck(std::span<const u8>(send_buffer + CheckBytes, size - CheckBytes), connection.session_key));

        for (u32 copy = 0; copy < DisconnectCopies; ++copy)
        {
            io.send(io.user, connection.address, std::span<const u8>(send_buffer, size));
        }
    }

    void End(ConnectionId id, DisconnectReason reason)
    {
        Connection& connection = connections[id];

        if (connection.state == ConnectionState::Disconnected)
        {
            return;
        }

        const bool report = connection.reported || client;
        connection.Reset();
        messages[id].Reset();

        if (report && handler.disconnected != nullptr)
        {
            handler.disconnected(handler.user, id, reason);
        }
    }

    void MakeConnected(ConnectionId id, double now)
    {
        Connection& connection = connections[id];
        connection.state = ConnectionState::Connected;
        connection.reported = true;
        connection.last_received = now;
        connection.window_start = now;

        if (handler.connected != nullptr)
        {
            handler.connected(handler.user, id);
        }
    }

    // Reports a packet's fate. False when the handler ended the connection.
    bool Resolve(ConnectionId id, Connection::Sent& sent, bool acked)
    {
        Connection& connection = connections[id];
        sent.fate = acked ? Connection::Fate::Acked : Connection::Fate::Lost;
        connection.AddOutcome(!acked);

        if (acked)
        {
            ++connection.stats.packets_acked;
            ADD_COUNTER_STAT(PacketsAcked, 1);
            AckMessages(id, sent.sequence % Window);
        }
        else
        {
            ++connection.stats.packets_lost;
            ADD_COUNTER_STAT(PacketsLost, 1);
        }

        if (!sent.report || handler.delivered == nullptr)
        {
            return true;
        }

        const u32 generation = connection.generation;
        handler.delivered(handler.user, id, sent.sequence, acked);

        return connection.generation == generation;
    }

    // The reliable messages a packet carried arrived. A lost packet's are sent again when due.
    void AckMessages(ConnectionId id, u32 slot)
    {
        Messages& queue = messages[id];

        for (u32 index = 0; index < queue.carried_count[slot]; ++index)
        {
            const u16 message_id = queue.carried[slot][index];
            Messages::Outgoing& message = queue.outgoing[message_id % MessageWindow];

            if (message.in_use && message.id == message_id)
            {
                message.acked = true;
            }
        }

        while (queue.oldest_id != queue.next_id)
        {
            Messages::Outgoing& oldest = queue.outgoing[queue.oldest_id % MessageWindow];

            if (oldest.in_use && !oldest.acked)
            {
                break;
            }

            oldest.in_use = false;
            ++queue.oldest_id;
        }
    }

    static double GetResendInterval(const Connection& connection)
    {
        return (std::max)(1.25 * (connection.has_rtt ? connection.rtt : 0.1), 0.033);
    }

    // A reliable message never sent, or not acked in time. The application may send no packets
    // of its own, so Update sends one for these.
    bool HasDueMessages(ConnectionId id, double now) const
    {
        const Messages& queue = messages[id];
        const double resend = GetResendInterval(connections[id]);

        for (u16 message_id = queue.oldest_id; message_id != queue.next_id; ++message_id)
        {
            const Messages::Outgoing& message = queue.outgoing[message_id % MessageWindow];

            if (message.in_use && !message.acked && (!message.sent || now - message.last_sent >= resend))
            {
                return true;
            }
        }

        return false;
    }

    // The reliable messages due, oldest first, then the unreliable ones queued, each list ended
    // by a 0 bit. Whatever does not fit waits for the next packet, or for an unreliable one is
    // dropped.
    void WriteMessages(ConnectionId id, u32 slot, ArchiveWriter& writer, double now)
    {
        Connection& connection = connections[id];
        Messages& queue = messages[id];
        u8& carried = queue.carried_count[slot];
        carried = 0;

        const double resend = GetResendInterval(connection);

        for (u16 message_id = queue.oldest_id; message_id != queue.next_id && carried < MaxPacketMessages; ++message_id)
        {
            Messages::Outgoing& message = queue.outgoing[message_id % MessageWindow];

            if (!message.in_use || message.acked || (message.sent && now - message.last_sent < resend))
            {
                continue;
            }

            const ArchiveWriter::Mark mark = writer.GetMark();
            writer.WriteBool(true);
            writer.WriteBits(message_id, 16);
            writer.WriteBool(message.ordered);
            writer.Serialize(static_cast<u32>(message.size), Encoding::VarUInt{});
            writer.SerializeBytes(message.bytes, message.size);

            // Room left for the two lists' ends.
            if (writer.IsError() || writer.GetBitsAvailable() < 2)
            {
                writer.Rewind(mark);
                break;
            }

            ++(message.sent ? connection.stats.messages_resent : connection.stats.messages_out);
            message.sent = true;
            message.last_sent = now;
            queue.carried[slot][carried++] = message_id;
        }

        writer.WriteBool(false);

        for (u32 offset = 0; offset + 2 <= queue.unreliable_bytes;)
        {
            const u32 size = queue.unreliable[offset] | static_cast<u32>(queue.unreliable[offset + 1]) << 8;
            const ArchiveWriter::Mark mark = writer.GetMark();
            writer.WriteBool(true);
            writer.Serialize(size, Encoding::VarUInt{});
            writer.SerializeBytes(queue.unreliable + offset + 2, size);

            if (writer.IsError() || writer.GetBitsAvailable() < 1)
            {
                writer.Rewind(mark);
                ++connection.stats.unreliable_dropped;
            }
            else
            {
                ++connection.stats.messages_out;
            }

            offset += 2 + size;
        }

        queue.unreliable_bytes = 0;
        writer.WriteBool(false);
    }

    // Delivers the message. False when the handler ended the connection.
    bool Deliver(ConnectionId id, std::span<const u8> message)
    {
        ++connections[id].stats.messages_in;

        if (handler.message == nullptr)
        {
            return true;
        }

        const u32 generation = connections[id].generation;
        handler.message(handler.user, id, message);

        return connections[id].generation == generation;
    }

    bool ReceiveReliable(ConnectionId id, u16 message_id, bool ordered, std::span<const u8> bytes)
    {
        Messages& queue = messages[id];

        // Already received and passed, or further ahead than a sender keeps in flight.
        if (static_cast<u16>(message_id - queue.receive_base) >= MessageWindow)
        {
            return true;
        }

        Messages::Incoming& incoming = queue.incoming[message_id % MessageWindow];

        if (incoming.received && incoming.id == message_id)
        {
            return true;
        }

        incoming.id = message_id;
        incoming.received = true;
        incoming.held = ordered;

        if (ordered)
        {
            incoming.size = static_cast<u16>(bytes.size());
            std::memcpy(incoming.bytes, bytes.data(), bytes.size());
        }
        else if (!Deliver(id, bytes))
        {
            return false;
        }

        // Ordered messages go once every message before them has come.
        while (true)
        {
            Messages::Incoming& next = queue.incoming[queue.receive_base % MessageWindow];

            if (!next.received || next.id != queue.receive_base)
            {
                return true;
            }

            const bool held = next.held;
            next.received = false;
            next.held = false;
            ++queue.receive_base;

            if (held && !Deliver(id, std::span<const u8>(next.bytes, next.size)))
            {
                return false;
            }
        }
    }

    // False when the lists are malformed, which drops the packet, or the handler ended the
    // connection.
    bool ReadMessages(ConnectionId id, ArchiveReader& reader)
    {
        u8 bytes[NET_MAX_MESSAGE_BYTES];

        for (u32 list = 0; list < 2; ++list)
        {
            const bool reliable = list == 0;

            while (reader.ReadBool())
            {
                u16 message_id = 0;
                bool ordered = false;

                if (reliable)
                {
                    message_id = static_cast<u16>(reader.ReadBits(16));
                    ordered = reader.ReadBool();
                }

                u32 size = 0;
                reader.Serialize(size, Encoding::VarUInt{});

                if (reader.IsError() || size > NET_MAX_MESSAGE_BYTES)
                {
                    Drop(NetDrop::Malformed);
                    return false;
                }

                reader.SerializeBytes(bytes, size);

                if (reader.IsError())
                {
                    Drop(NetDrop::Malformed);
                    return false;
                }

                const std::span<const u8> message(bytes, size);

                if (reliable ? !ReceiveReliable(id, message_id, ordered, message) : !Deliver(id, message))
                {
                    return false;
                }
            }

            if (reader.IsError())
            {
                Drop(NetDrop::Malformed);
                return false;
            }
        }

        return true;
    }

    bool Ack(ConnectionId id, u16 sequence)
    {
        Connection& connection = connections[id];
        Connection::Sent& sent = connection.sent[sequence % Window];

        if (sent.sequence != sequence || sent.fate != Connection::Fate::Pending)
        {
            return true;
        }

        if (!connection.has_largest_acked || SequenceGreater(sequence, connection.largest_acked))
        {
            connection.has_largest_acked = true;
            connection.largest_acked = sequence;
        }

        return Resolve(id, sent, true);
    }

    // Every packet that acks one gives a sample, not only the first, so the samples are not
    // only those whose way back was quick.
    void SampleRtt(Connection& connection, u16 ack, u32 ack_delay, double now)
    {
        const Connection::Sent& sent = connection.sent[ack % Window];

        if (sent.sequence != ack || (sent.fate != Connection::Fate::Pending && sent.fate != Connection::Fate::Acked))
        {
            return;
        }

        const double sample = now - sent.time - ack_delay * AckDelayUnit;

        if (sample >= 0.0)
        {
            connection.AddRttSample(sample);
        }
    }

    bool DetectLoss(ConnectionId id, double now)
    {
        Connection& connection = connections[id];

        // Older packets were sent earlier and have no longer to wait, so the walk stops at the
        // first one still in time.
        while (connection.oldest_pending != connection.next_sequence)
        {
            Connection::Sent& sent = connection.sent[connection.oldest_pending % Window];

            if (sent.sequence == connection.oldest_pending && sent.fate == Connection::Fate::Pending)
            {
                if (now - sent.time <= connection.GetLossTimeout(sent.sequence, settings.keepalive))
                {
                    break;
                }

                if (!Resolve(id, sent, false))
                {
                    return false;
                }
            }

            ++connection.oldest_pending;
        }

        return true;
    }

    void SendPayload(ConnectionId id, double now, bool from_application)
    {
        Connection& connection = connections[id];
        const u32 generation = connection.generation;
        const u16 sequence = connection.next_sequence;
        Connection::Sent& slot = connection.sent[sequence % Window];

        // Its slot is needed again, so a packet still unanswered after 256 more is lost.
        if (slot.fate == Connection::Fate::Pending && !Resolve(id, slot, false))
        {
            return;
        }

        ++connection.next_sequence;

        if (static_cast<u16>(connection.next_sequence - connection.oldest_pending) > Window)
        {
            connection.oldest_pending = static_cast<u16>(connection.next_sequence - Window);
        }

        ArchiveWriter writer(Body(settings.max_packet_bytes));
        writer.WriteBits(static_cast<u32>(PacketType::Payload), TypeBits);
        writer.WriteBits(sequence, 16);
        writer.WriteBool(connection.has_accepted);

        if (connection.has_accepted)
        {
            writer.WriteBits(connection.newest_accepted, 16);
            writer.WriteBits(connection.GetAckBits(), 32);
            writer.WriteBits(connection.GetAckDelay(now), AckDelayBits);
        }

        WriteMessages(id, sequence % Window, writer, now);

        if (from_application && handler.write != nullptr)
        {
            const ArchiveWriter::Mark mark = writer.GetMark();
            handler.write(handler.user, id, sequence, writer);

            if (connection.generation != generation)
            {
                return;
            }

            if (writer.IsError())
            {
                ensure(false, "The application's section of a packet did not fit");
                writer.Rewind(mark);
            }
        }

        slot = { now, sequence, Connection::Fate::Pending, from_application };

        const u32 size = Seal(writer, connection.address, connection.session_key, now);
        connection.last_sent = now;
        ++connection.stats.packets_out;
        connection.window_bytes_out += size + HeaderOverhead;
    }

    void ReceiveRequest(const NetAddress& from, ArchiveReader& reader, double now)
    {
        const u32 version = reader.ReadBits(16);
        const u64 protocol = reader.ReadBits64(64);
        const u64 client_salt = reader.ReadBits64(64);

        if (reader.IsError() || !listening)
        {
            Drop(NetDrop::Malformed);
            return;
        }

        // A client already connected, whose request was late.
        if (Find(from) >= 0)
        {
            return;
        }

        if (!AllowHandshake(from, now))
        {
            Drop(NetDrop::RateLimited);
            return;
        }

        if (version != Version || protocol != settings.protocol)
        {
            SendDenied(from, client_salt, DisconnectReason::VersionMismatch, now);
            return;
        }

        if (FindFree() < 0)
        {
            SendDenied(from, client_salt, DisconnectReason::Full, now);
            return;
        }

        ArchiveWriter writer(Body(settings.max_packet_bytes));
        writer.WriteBits(static_cast<u32>(PacketType::Challenge), TypeBits);
        writer.WriteBits64(client_salt, 64);
        writer.WriteBits64(DeriveServerSalt(from, client_salt), 64);
        Seal(writer, from, HandshakeSeed, now);
    }

    void ReceiveResponse(const NetAddress& from, ArchiveReader& reader, double now)
    {
        const u64 client_salt = reader.ReadBits64(64);
        const u64 server_salt = reader.ReadBits64(64);

        // A server salt this server did not give the address, so not from one that saw the challenge.
        if (reader.IsError() || !listening || server_salt != DeriveServerSalt(from, client_salt))
        {
            Drop(NetDrop::Malformed);
            return;
        }

        if (!AllowHandshake(from, now))
        {
            Drop(NetDrop::RateLimited);
            return;
        }

        const i32 existing = Find(from);

        if (existing >= 0)
        {
            Connection& connection = connections[existing];

            // The Accepted was lost, so it goes again.
            if (connection.client_salt == client_salt && connection.server_salt == server_salt)
            {
                SendSimple(PacketType::Accepted, connection, now);
            }

            return;
        }

        const i32 free = FindFree();

        if (free < 0)
        {
            SendDenied(from, client_salt, DisconnectReason::Full, now);
            return;
        }

        Connection& connection = connections[free];
        connection.state = ConnectionState::Connecting;
        connection.address = from;
        connection.client_salt = client_salt;
        connection.server_salt = server_salt;
        connection.session_key = SessionKey(client_salt, server_salt, settings.protocol);
        connection.started = true;
        connection.start_time = now;
        connection.last_received = now;
        connection.last_sent = now;

        SendSimple(PacketType::Accepted, connection, now);
    }

    void ReceiveChallenge(const NetAddress& from, ArchiveReader& reader, double now)
    {
        const u64 client_salt = reader.ReadBits64(64);
        const u64 server_salt = reader.ReadBits64(64);
        Connection& connection = connections[0];

        if (reader.IsError() || !client || connection.state != ConnectionState::Connecting || !(connection.address == from)
            || connection.client_salt != client_salt)
        {
            Drop(NetDrop::Malformed);
            return;
        }

        if (connection.challenged)
        {
            return;
        }

        connection.challenged = true;
        connection.server_salt = server_salt;
        connection.session_key = SessionKey(client_salt, server_salt, settings.protocol);
        SendRequest(connection, now);
    }

    void ReceiveDenied(const NetAddress& from, ArchiveReader& reader)
    {
        const u64 client_salt = reader.ReadBits64(64);
        const DisconnectReason reason = static_cast<DisconnectReason>(reader.ReadBits(4));
        const Connection& connection = connections[0];

        if (reader.IsError() || !client || connection.state != ConnectionState::Connecting || !(connection.address == from)
            || connection.client_salt != client_salt || (reason != DisconnectReason::VersionMismatch && reason != DisconnectReason::Full))
        {
            Drop(NetDrop::Malformed);
            return;
        }

        End(0, reason);
    }

    void ReceivePayload(ConnectionId id, ArchiveReader& reader, u32 size, double now)
    {
        Connection& connection = connections[id];
        const u16 sequence = static_cast<u16>(reader.ReadBits(16));
        const bool has_ack = reader.ReadBool();
        u16 ack = 0;
        u32 ack_bits = 0;
        u32 ack_delay = 0;

        if (has_ack)
        {
            ack = static_cast<u16>(reader.ReadBits(16));
            ack_bits = reader.ReadBits(32);
            ack_delay = reader.ReadBits(AckDelayBits);
        }

        if (reader.IsError())
        {
            Drop(NetDrop::Malformed);
            return;
        }

        bool newest = false;

        if (!connection.Remember(sequence, newest))
        {
            return;
        }

        connection.last_received = now;
        ++connection.stats.packets_in;
        connection.window_bytes_in += size + HeaderOverhead;

        const u32 generation = connection.generation;

        if (connection.state == ConnectionState::Connecting)
        {
            MakeConnected(id, now);

            if (connection.generation != generation)
            {
                return;
            }
        }

        if (has_ack)
        {
            SampleRtt(connection, ack, ack_delay, now);

            if (!Ack(id, ack))
            {
                return;
            }

            for (u32 bit = 0; bit < 32; ++bit)
            {
                if ((ack_bits & (1u << bit)) != 0 && !Ack(id, static_cast<u16>(ack - 1 - bit)))
                {
                    return;
                }
            }
        }

        if (!ReadMessages(id, reader))
        {
            return;
        }

        const bool accepted = handler.read == nullptr || handler.read(handler.user, id, sequence, newest, reader);

        if (connection.generation == generation && accepted)
        {
            connection.Accept(sequence, now);
        }
    }

    void Process(const NetAddress& from, std::span<const u8> datagram, double now)
    {
        if (datagram.size() < CheckBytes + 1)
        {
            Drop(NetDrop::TooShort);
            return;
        }

        const std::span<const u8> body = datagram.subspan(CheckBytes);
        const u32 check = LoadCheck(datagram.data());
        ArchiveReader reader(body);
        const u32 type = reader.ReadBits(TypeBits);

        if (type >= static_cast<u32>(PacketType::Count))
        {
            Drop(NetDrop::UnknownType);
            return;
        }

        switch (static_cast<PacketType>(type))
        {
            case PacketType::ConnectionRequest:
            case PacketType::ChallengeResponse:
            {
                if (datagram.size() < NET_MAX_PACKET_BYTES)
                {
                    Drop(NetDrop::TooShort);
                    return;
                }

                if (ComputeCheck(body, HandshakeSeed) != check)
                {
                    Drop(NetDrop::Check);
                    return;
                }

                if (static_cast<PacketType>(type) == PacketType::ConnectionRequest)
                {
                    ReceiveRequest(from, reader, now);
                }
                else
                {
                    ReceiveResponse(from, reader, now);
                }

                return;
            }

            case PacketType::Challenge:
            case PacketType::Denied:
            {
                if (ComputeCheck(body, HandshakeSeed) != check)
                {
                    Drop(NetDrop::Check);
                    return;
                }

                if (static_cast<PacketType>(type) == PacketType::Challenge)
                {
                    ReceiveChallenge(from, reader, now);
                }
                else
                {
                    ReceiveDenied(from, reader);
                }

                return;
            }

            default:
                break;
        }

        const i32 found = Find(from);

        if (found < 0 || !KnowsSession(connections[found]) || (client && !connections[found].challenged))
        {
            Drop(NetDrop::UnknownAddress);
            return;
        }

        const ConnectionId id = static_cast<ConnectionId>(found);
        Connection& connection = connections[id];

        if (ComputeCheck(body, connection.session_key) != check)
        {
            Drop(NetDrop::Check);
            return;
        }

        switch (static_cast<PacketType>(type))
        {
            case PacketType::Accepted:
                if (!client)
                {
                    Drop(NetDrop::Malformed);
                }
                else if (connection.state == ConnectionState::Connecting)
                {
                    MakeConnected(id, now);
                }
                else
                {
                    connection.last_received = now;
                }

                return;

            case PacketType::Payload:
                ReceivePayload(id, reader, static_cast<u32>(datagram.size()), now);
                return;

            case PacketType::Disconnect:
                End(id, DisconnectReason::Remote);
                return;

            default:
                Drop(NetDrop::UnknownType);
                return;
        }
    }

    void PollResolution()
    {
        if (resolution == nullptr || !resolution->done)
        {
            return;
        }

        const NetAddress address = resolution->address;
        resolution.reset();

        if (connections[0].state != ConnectionState::Resolving)
        {
            return;
        }

        if (!address.IsValid())
        {
            End(0, DisconnectReason::ResolveFailed);
            return;
        }

        StartConnecting(address);
    }

    void StartConnecting(const NetAddress& address)
    {
        Connection& connection = connections[0];
        connection.state = ConnectionState::Connecting;
        connection.address = address;
        connection.client_salt = random();
        connection.challenged = false;
        connection.started = false;
    }

    bool OpenClientSocket()
    {
        if (socket.IsOpen())
        {
            return true;
        }

        return socket.Open({});
    }
};

Net::Endpoint::Endpoint(const EndpointSettings& settings, const NetHandler& handler)
    : state(std::make_unique<EndpointState>(settings, handler))
{
    state->io = state->socket.GetIO();
}

Net::Endpoint::~Endpoint()
{
    EndpointState& s = *state;

    for (Connection& connection : s.connections)
    {
        if (connection.state != ConnectionState::Disconnected && s.KnowsSession(connection))
        {
            s.SendDisconnect(connection, 0.0, false);
        }
    }
}

bool Net::Endpoint::Listen(u16 port)
{
    EndpointState& s = *state;
    ensure(!s.client, "A client endpoint cannot listen");

    if (s.client)
    {
        return false;
    }

    if (!s.socket.IsOpen() && !s.socket.Open({ .port = port, .buffer_bytes = ServerSocketBuffer }))
    {
        return false;
    }

    s.listening = true;

    return true;
}

void Net::Endpoint::Connect(std::string_view address, u16 default_port)
{
    NetAddress parsed;

    if (NetAddress::Parse(address, parsed, default_port))
    {
        Connect(parsed);
        return;
    }

    EndpointState& s = *state;
    ensure(!s.listening, "A server endpoint cannot connect");

    if (s.listening)
    {
        return;
    }

    Disconnect(0);
    s.client = true;

    if (!s.OpenClientSocket())
    {
        s.connections[0].state = ConnectionState::Resolving;
        s.End(0, DisconnectReason::Broken);
        return;
    }

    s.connections[0].state = ConnectionState::Resolving;
    s.resolution = std::make_shared<Resolution>();
    const bool ipv4_only = s.socket.GetFamily() == NetFamily::IPv4;
    Spawn(ResolveInto(s.resolution, std::string(address), default_port, ipv4_only));
}

void Net::Endpoint::Connect(const NetAddress& address)
{
    EndpointState& s = *state;
    ensure(!s.listening, "A server endpoint cannot connect");

    if (s.listening)
    {
        return;
    }

    Disconnect(0);
    s.client = true;
    s.resolution.reset();

    if (!s.OpenClientSocket() || !address.IsValid() || address.port == 0)
    {
        s.connections[0].state = ConnectionState::Connecting;
        s.End(0, address.IsValid() && address.port != 0 ? DisconnectReason::Broken : DisconnectReason::ResolveFailed);
        return;
    }

    s.StartConnecting(address);
}

void Net::Endpoint::Disconnect(ConnectionId connection, DisconnectReason reason)
{
    EndpointState& s = *state;

    if (connection >= s.connections.size() || s.connections[connection].state == ConnectionState::Disconnected)
    {
        return;
    }

    Connection& target = s.connections[connection];

    if (target.state == ConnectionState::Resolving)
    {
        s.resolution.reset();
    }
    else if (s.KnowsSession(target))
    {
        s.SendDisconnect(target, target.last_sent, true);
    }

    s.End(connection, reason);
}

void Net::Endpoint::Receive(double now)
{
    EndpointState& s = *state;
    s.PollResolution();

    for (u32 count = 0; count < ReceivesPerCall; ++count)
    {
        NetAddress from;
        const u32 size = s.io.receive(s.io.user, from, std::span<u8>(s.receive_buffer));

        if (size == 0)
        {
            break;
        }

        ++s.stats.datagrams_in;
        s.Process(from, std::span<const u8>(s.receive_buffer, size), now);
    }
}

void Net::Endpoint::Update(double now)
{
    EndpointState& s = *state;
    s.PollResolution();

    for (ConnectionId id = 0; id < s.connections.size(); ++id)
    {
        Connection& connection = s.connections[id];

        switch (connection.state)
        {
            case ConnectionState::Disconnected:
            case ConnectionState::Resolving:
                break;

            case ConnectionState::Connecting:
            {
                if (!connection.started)
                {
                    connection.started = true;
                    connection.start_time = now;
                    connection.last_handshake = -1.0e9;
                }

                if (now - connection.start_time > s.settings.connect_timeout)
                {
                    s.End(id, DisconnectReason::Timeout);
                }
                else if (s.client && now - connection.last_handshake >= HandshakeResend)
                {
                    s.SendRequest(connection, now);
                }

                break;
            }

            case ConnectionState::Connected:
            {
                if (now - connection.last_received > s.settings.timeout)
                {
                    s.End(id, DisconnectReason::Timeout);
                    break;
                }

                if (!s.DetectLoss(id, now))
                {
                    break;
                }

                if (now - connection.last_sent >= s.settings.keepalive || s.HasDueMessages(id, now))
                {
                    s.SendPayload(id, now, false);
                }

                connection.UpdateBandwidth(now);
                break;
            }
        }
    }

    s.simulator.Flush(s.io, now);
}

void Net::Endpoint::Send(ConnectionId connection, double now)
{
    EndpointState& s = *state;

    if (connection >= s.connections.size() || s.connections[connection].state != ConnectionState::Connected)
    {
        return;
    }

    s.SendPayload(connection, now, true);
    s.simulator.Flush(s.io, now);
}

bool Net::Endpoint::QueueMessage(ConnectionId connection, Delivery delivery, std::span<const u8> message)
{
    EndpointState& s = *state;

    if (connection >= s.connections.size() || s.connections[connection].state != ConnectionState::Connected || message.size() > NET_MAX_MESSAGE_BYTES)
    {
        return false;
    }

    Messages& queue = s.messages[connection];

    if (delivery == Delivery::Unreliable)
    {
        if (queue.unreliable_bytes + 2 + message.size() > sizeof(queue.unreliable))
        {
            ++s.connections[connection].stats.unreliable_dropped;
            return false;
        }

        u8* entry = queue.unreliable + queue.unreliable_bytes;
        entry[0] = static_cast<u8>(message.size());
        entry[1] = static_cast<u8>(message.size() >> 8);
        std::memcpy(entry + 2, message.data(), message.size());
        queue.unreliable_bytes += 2 + static_cast<u32>(message.size());

        return true;
    }

    if (queue.GetInFlight() >= MessageWindow)
    {
        Disconnect(connection, DisconnectReason::Broken);
        return false;
    }

    Messages::Outgoing& outgoing = queue.outgoing[queue.next_id % MessageWindow];
    outgoing.id = queue.next_id;
    outgoing.size = static_cast<u16>(message.size());
    outgoing.in_use = true;
    outgoing.acked = false;
    outgoing.ordered = delivery == Delivery::ReliableOrdered;
    outgoing.sent = false;
    std::memcpy(outgoing.bytes, message.data(), message.size());
    ++queue.next_id;

    return true;
}

ConnectionState Net::Endpoint::GetState(ConnectionId connection) const
{
    return connection < state->connections.size() ? state->connections[connection].state : ConnectionState::Disconnected;
}

ConnectionStats Net::Endpoint::GetStats(ConnectionId connection) const
{
    if (connection >= state->connections.size())
    {
        return {};
    }

    ConnectionStats stats = state->connections[connection].GetStats();
    stats.reliable_in_flight = state->messages[connection].GetInFlight();

    return stats;
}

NetAddress Net::Endpoint::GetAddress(ConnectionId connection) const
{
    return connection < state->connections.size() ? state->connections[connection].address : NetAddress{};
}

EndpointStats Net::Endpoint::GetEndpointStats() const
{
    return state->stats;
}

u16 Net::Endpoint::GetPort() const
{
    return state->socket.GetPort();
}
