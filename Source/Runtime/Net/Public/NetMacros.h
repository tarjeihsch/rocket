#pragma once

// The largest packet an endpoint sends. With the IP and UDP headers it stays under 1,280 bytes,
// the smallest MTU IPv6 allows, so no packet is fragmented.
#ifndef NET_MAX_PACKET_BYTES
#define NET_MAX_PACKET_BYTES 1200
#endif

#ifndef NET_MAX_MESSAGE_BYTES
#define NET_MAX_MESSAGE_BYTES 256
#endif

// Reliable messages in flight on one connection.
#ifndef NET_MESSAGE_WINDOW
#define NET_MESSAGE_WINDOW 256
#endif

// What a datagram is received into: an Ethernet frame's payload, so a datagram larger than a
// packet is seen whole and dropped rather than cut short.
#define NET_MAX_DATAGRAM_BYTES 1500

static_assert(NET_MAX_PACKET_BYTES <= NET_MAX_DATAGRAM_BYTES);
