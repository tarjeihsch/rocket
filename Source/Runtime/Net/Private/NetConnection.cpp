#include "NetConnection.h"

#include <cmath>

#include <Hash.h>

u32 Net::ComputeCheck(std::span<const u8> body, u64 seed)
{
    const u64 hash = HashBytes(body, seed);

    return static_cast<u32>(hash ^ (hash >> 32));
}

u32 Net::LoadCheck(const u8* bytes)
{
    return static_cast<u32>(bytes[0]) | static_cast<u32>(bytes[1]) << 8 | static_cast<u32>(bytes[2]) << 16 | static_cast<u32>(bytes[3]) << 24;
}

void Net::StoreCheck(u8* bytes, u32 check)
{
    bytes[0] = static_cast<u8>(check);
    bytes[1] = static_cast<u8>(check >> 8);
    bytes[2] = static_cast<u8>(check >> 16);
    bytes[3] = static_cast<u8>(check >> 24);
}

u64 Net::SessionKey(u64 client_salt, u64 server_salt, u64 protocol)
{
    u8 key[24];

    for (u32 index = 0; index < 8; ++index)
    {
        key[index] = static_cast<u8>(client_salt >> (index * 8));
        key[8 + index] = static_cast<u8>(server_salt >> (index * 8));
        key[16 + index] = static_cast<u8>(protocol >> (index * 8));
    }

    return HashBytes(std::span<const u8>(key, sizeof(key)), 0x53455353494f4e31ull);
}

void Net::Messages::Reset()
{
    next_id = 0;
    oldest_id = 0;
    receive_base = 0;
    unreliable_bytes = 0;

    for (Outgoing& message : outgoing)
    {
        message.in_use = false;
    }

    for (Incoming& message : incoming)
    {
        message.received = false;
        message.held = false;
    }

    for (u8& count : carried_count)
    {
        count = 0;
    }
}

void Net::Connection::Reset()
{
    const u32 next_generation = generation + 1;
    *this = Connection{};
    generation = next_generation;
}

u32 Net::Connection::GetAckBits() const
{
    u32 bits = 0;

    for (u32 bit = 0; bit < 32; ++bit)
    {
        const u16 sequence = static_cast<u16>(newest_accepted - 1 - bit);
        const Received& entry = received[sequence % Window];

        if (entry.sequence == sequence && entry.arrival == Arrival::Accepted)
        {
            bits |= 1u << bit;
        }
    }

    return bits;
}

bool Net::Connection::Remember(u16 sequence, bool& newest)
{
    newest = !has_received || SequenceGreater(sequence, newest_received);

    if (!newest)
    {
        if (static_cast<u16>(newest_received - sequence) >= Window)
        {
            ++stats.packets_stale;
            return false;
        }

        const Received& entry = received[sequence % Window];

        if (entry.sequence == sequence && entry.arrival != Arrival::None)
        {
            ++stats.packets_duplicate;
            return false;
        }
    }
    else if (has_received)
    {
        // The sequences skipped were not received, whatever their slots held before.
        u32 cleared = 0;

        for (u16 skipped = static_cast<u16>(newest_received + 1); skipped != sequence && cleared < Window; ++skipped, ++cleared)
        {
            received[skipped % Window].arrival = Arrival::None;
        }
    }

    if (newest)
    {
        has_received = true;
        newest_received = sequence;
    }

    received[sequence % Window] = { sequence, Arrival::Received };

    return true;
}

void Net::Connection::Accept(u16 sequence, double now)
{
    received[sequence % Window].arrival = Arrival::Accepted;

    if (!has_accepted || SequenceGreater(sequence, newest_accepted))
    {
        has_accepted = true;
        newest_accepted = sequence;
        newest_accepted_time = now;
    }
}

u32 Net::Connection::GetAckDelay(double now) const
{
    const double units = (now - newest_accepted_time) / AckDelayUnit + 0.5;
    const u32 most = (1u << AckDelayBits) - 1;

    return units <= 0.0 ? 0 : units >= most ? most : static_cast<u32>(units);
}

void Net::Connection::AddRttSample(double seconds)
{
    const float sample = static_cast<float>(seconds);

    if (!has_rtt)
    {
        has_rtt = true;
        rtt = sample;
        rtt_variance = sample * 0.5f;
        return;
    }

    rtt_variance = 0.75f * rtt_variance + 0.25f * std::fabs(rtt - sample);
    rtt = 0.875f * rtt + 0.125f * sample;
}

void Net::Connection::AddOutcome(bool lost)
{
    u64& word = outcomes[outcome_next / 64];
    const u64 bit = 1ull << (outcome_next % 64);

    if (outcome_count == Window && (word & bit) != 0)
    {
        --outcome_lost;
    }

    if (lost)
    {
        word |= bit;
        ++outcome_lost;
    }
    else
    {
        word &= ~bit;
    }

    outcome_next = (outcome_next + 1) % Window;
    outcome_count = outcome_count < Window ? outcome_count + 1 : Window;
}

double Net::Connection::GetLossTimeout(u16 sequence, double keepalive) const
{
    const double expected = has_rtt ? rtt + 4.0 * rtt_variance : 0.75;

    if (has_largest_acked && SequenceGreater(largest_acked, sequence))
    {
        return expected + 0.01;
    }

    return expected + keepalive + 0.05;
}

void Net::Connection::UpdateBandwidth(double now)
{
    const double elapsed = now - window_start;

    if (elapsed < 1.0)
    {
        return;
    }

    stats.kbps_in = static_cast<float>(window_bytes_in * 8 / 1000.0 / elapsed);
    stats.kbps_out = static_cast<float>(window_bytes_out * 8 / 1000.0 / elapsed);
    window_start = now;
    window_bytes_in = 0;
    window_bytes_out = 0;
}

ConnectionStats Net::Connection::GetStats() const
{
    ConnectionStats result = stats;
    result.rtt = rtt;
    result.jitter = rtt_variance;
    result.loss = outcome_count > 0 ? static_cast<float>(outcome_lost) / outcome_count : 0.0f;

    return result;
}
