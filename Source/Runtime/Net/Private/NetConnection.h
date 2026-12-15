#pragma once

#include <span>

#include <NetTypes.h>

namespace Net
{
    // Net's own wire version, which both ends must have.
    inline constexpr u32 Version = 1;

    // The integrity check of a handshake packet is seeded with this, the same for every
    // protocol, so two ends that differ can still tell each other so.
    inline constexpr u64 HandshakeSeed = 0x524f434b45544e31ull;

    inline constexpr u32 CheckBytes = 4;
    inline constexpr u32 TypeBits = 3;
    inline constexpr u32 Window = 256;

    // How long a side held the newest packet it acks before sending, in quarter milliseconds,
    // so the other side's RTT leaves it out.
    inline constexpr u32 AckDelayBits = 10;
    inline constexpr double AckDelayUnit = 0.00025;

    // IP and UDP, counted in the bandwidth.
    inline constexpr u32 HeaderOverhead = 28;

    enum class PacketType : u8
    {
        ConnectionRequest,
        Challenge,
        ChallengeResponse,
        Accepted,
        Denied,
        Payload,
        Disconnect,
        Count,
    };

    // Newer by RFC 1982: less than half the sequence space ahead.
    constexpr bool SequenceGreater(u16 a, u16 b)
    {
        return a != b && static_cast<u16>(a - b) < 32768;
    }

    u32 ComputeCheck(std::span<const u8> body, u64 seed);
    u32 LoadCheck(const u8* bytes);
    void StoreCheck(u8* bytes, u32 check);

    u64 SessionKey(u64 client_salt, u64 server_salt, u64 protocol);

    inline constexpr u32 MessageWindow = NET_MESSAGE_WINDOW;
    static_assert(MessageWindow >= 1 && MessageWindow <= 32768 && (MessageWindow & (MessageWindow - 1)) == 0);

    // The most reliable messages one packet carries, so a packet's slot can name them.
    inline constexpr u32 MaxPacketMessages = 32;

    // A connection's messages. Kept apart from Connection, which is reset by assignment, so
    // resetting this clears its flags and leaves its buffers.
    struct Messages
    {
        struct Outgoing
        {
            double last_sent = 0.0;
            u16 id = 0;
            u16 size = 0;
            bool in_use = false;
            bool acked = false;
            bool ordered = false;
            bool sent = false;
            u8 bytes[NET_MAX_MESSAGE_BYTES];
        };

        struct Incoming
        {
            u16 id = 0;
            u16 size = 0;
            bool received = false;
            bool held = false;
            u8 bytes[NET_MAX_MESSAGE_BYTES];
        };

        u16 next_id = 0;
        u16 oldest_id = 0;
        Outgoing outgoing[MessageWindow];

        // The lowest ID not yet received. Every one below it was.
        u16 receive_base = 0;
        Incoming incoming[MessageWindow];

        // The reliable messages each sent packet carried, by its slot in Connection::sent.
        u16 carried[Window][MaxPacketMessages];
        u8 carried_count[Window] = {};

        // The unreliable messages for the next packet, each a 16-bit size and its bytes.
        u8 unreliable[NET_MAX_PACKET_BYTES];
        u32 unreliable_bytes = 0;

        void Reset();

        u32 GetInFlight() const
        {
            return static_cast<u16>(next_id - oldest_id);
        }
    };

    struct Connection
    {
        enum class Fate : u8
        {
            None,
            Pending,
            Acked,
            Lost,
        };

        struct Sent
        {
            double time = 0.0;
            u16 sequence = 0;
            Fate fate = Fate::None;

            // Sent by Send, so delivered reports it. A keepalive is not reported.
            bool report = false;
        };

        enum class Arrival : u8
        {
            None,
            Received,
            Accepted,
        };

        struct Received
        {
            u16 sequence = 0;
            Arrival arrival = Arrival::None;
        };

        ConnectionState state = ConnectionState::Disconnected;

        // connected was called.
        bool reported = false;

        // A client that has the server's salt, so knows the session key.
        bool challenged = false;
        bool started = false;

        NetAddress address;
        u64 client_salt = 0;
        u64 server_salt = 0;
        u64 session_key = 0;

        double start_time = 0.0;
        double last_received = 0.0;
        double last_sent = 0.0;
        double last_handshake = 0.0;

        u16 next_sequence = 0;
        u16 oldest_pending = 0;
        bool has_largest_acked = false;
        u16 largest_acked = 0;
        Sent sent[Window];

        bool has_received = false;
        u16 newest_received = 0;
        bool has_accepted = false;
        u16 newest_accepted = 0;
        double newest_accepted_time = 0.0;
        Received received[Window];

        bool has_rtt = false;
        float rtt = 0.0f;
        float rtt_variance = 0.0f;

        // The fates of the last packets resolved, a bit set for each lost one.
        u64 outcomes[Window / 64] = {};
        u32 outcome_next = 0;
        u32 outcome_count = 0;
        u32 outcome_lost = 0;

        double window_start = 0.0;
        u64 window_bytes_in = 0;
        u64 window_bytes_out = 0;

        ConnectionStats stats;

        // Counts resets, so a callback that ended the connection is noticed.
        u32 generation = 0;

        void Reset();

        // The ack and ack bits of the packets accepted, for the next packet sent.
        u32 GetAckBits() const;

        // Remembers a packet received. False when it is a duplicate, or older than the window.
        bool Remember(u16 sequence, bool& newest);
        void Accept(u16 sequence, double now);
        u32 GetAckDelay(double now) const;

        void AddRttSample(double seconds);
        void AddOutcome(bool lost);
        // How long a packet waits for its ack before it is lost: less when a newer packet was
        // acked without it, and otherwise long enough for the other side's next keepalive.
        double GetLossTimeout(u16 sequence, double keepalive) const;
        void UpdateBandwidth(double now);
        ConnectionStats GetStats() const;
    };
}
