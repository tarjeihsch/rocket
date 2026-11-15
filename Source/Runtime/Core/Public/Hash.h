#pragma once

#include <CoreTypes.h>

#include <span>
#include <string_view>

// FNV-1a over the name. Being constexpr, a name hashes to the same value at
// compile time as it does at runtime, and the fixed algorithm keeps that value
// stable across compilers, standard library versions and the cooking tools,
// which std::hash does not promise.
//
// The seed continues the hash of something else, so a name hashed with the hash
// of its scope as the seed is unique to that scope.
constexpr u64 HashName(std::string_view name, u64 seed = 0xcbf29ce484222325ull)
{
    u64 hash = seed;

    for (const char character : name)
    {
        hash ^= static_cast<u64>(static_cast<unsigned char>(character));
        hash *= 0x100000001b3ull;
    }

    return hash;
}

constexpr u64 HashBytes(std::span<const u8> bytes, u64 seed = 0xcbf29ce484222325ull)
{
    u64 hash = seed;

    for (const u8 byte : bytes)
    {
        hash ^= static_cast<u64>(byte);
        hash *= 0x100000001b3ull;
    }

    return hash;
}
