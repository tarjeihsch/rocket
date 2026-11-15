#pragma once

#include <cstring>
#include <span>
#include <string>
#include <vector>

#include <Archive.h>
#include <CoreTypes.h>
#include <Log.h>

enum class CookEventType : u8
{
    TaskStarted,
    TaskFinished,
    Diagnostic,
    SessionFinished
};

struct CookEvent
{
    CookEventType type = CookEventType::Diagnostic;
    Log::Level severity = Log::Level::Info;
    bool failed = false;
    u32 line = 0;
    u32 column = 0;
    u32 count = 0;
    float duration = 0.0f;
    std::string source;
    std::string detail;
    std::string code;
    std::string message;

    friend Archive& operator<<(Archive& archive, CookEvent& event)
    {
        archive << event.type << event.severity << event.failed << event.line << event.column << event.count << event.duration;
        archive << event.source << event.detail << event.code << event.message;
        return archive;
    }
};

inline void AppendCookEvent(std::vector<u8>& stream, CookEvent& event)
{
    std::vector<u8> body;
    MemoryWriter writer(body);
    writer << event;

    const u32 size = static_cast<u32>(body.size());
    const u8* size_bytes = reinterpret_cast<const u8*>(&size);

    stream.insert(stream.end(), size_bytes, size_bytes + sizeof(size));
    stream.insert(stream.end(), body.begin(), body.end());
}

inline bool TakeCookEvent(std::vector<u8>& stream, CookEvent& event)
{
    u32 size = 0;

    if (stream.size() < sizeof(size))
    {
        return false;
    }

    std::memcpy(&size, stream.data(), sizeof(size));

    if (stream.size() - sizeof(size) < size)
    {
        return false;
    }

    MemoryReader reader(std::span<const u8>(stream.data() + sizeof(size), size));
    reader << event;

    stream.erase(stream.begin(), stream.begin() + sizeof(size) + size);

    return true;
}
