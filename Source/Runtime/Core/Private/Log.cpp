#include "Log.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <utility>

#include <Math/MathTypes.h>
#include <Utils/Time.h>

#if RK_PLATFORM_WINDOWS
    #include <io.h>
    #define IsTerminal _isatty
    #define FileDescriptor _fileno
#elif RK_PLATFORM_LINUX
    #include <unistd.h>
    #define IsTerminal isatty
    #define FileDescriptor fileno
#endif

namespace
{
    constexpr u32 kMessageLength = 2048;

    Log::Sink g_sink = nullptr;
    Log::Sink g_console_sink = nullptr;

    // The most messages the console queue keeps, and the queue.
    constexpr size_t kConsoleQueueCapacity = 256;

    struct ConsoleMessage
    {
        Log::Level level;
        std::string text;
        u64 ticks;
    };

    std::mutex g_console_queue_mutex;
    std::deque<ConsoleMessage> g_console_queue;
    bool g_console_queue_enabled = false;

    const u64 g_start_ticks = Clock::GetTicks();

    void DefaultSink(Log::Level level, const char* message)
    {
        FILE* stream = level == Log::Level::Info ? stdout : stderr;

        // The escape codes that make an error red go to a terminal only, so that a log
        // written to a file stays plain.
        const bool colored = level == Log::Level::Error && IsTerminal(FileDescriptor(stream));

        std::fprintf(stream, "%s%s%s", colored ? "\x1b[31m" : "", message, colored ? "\x1b[0m" : "");
    }

    bool IsSet(Log::Sinks sinks, Log::Sinks sink)
    {
        return (static_cast<u8>(sinks) & static_cast<u8>(sink)) != 0;
    }

    void PrintV(Log::Level level, Log::Sinks sinks, const char* format, va_list arguments)
    {
        const u64 ticks = Clock::GetTicks();

        char message[kMessageLength];
        std::vsnprintf(message, sizeof(message), format, arguments);

        if (IsSet(sinks, Log::Sinks::Terminal))
        {
            Log::Sink sink = g_sink != nullptr ? g_sink : DefaultSink;
            sink(level, message);
        }

        if (IsSet(sinks, Log::Sinks::Console))
        {
            if (g_console_sink != nullptr)
            {
                g_console_sink(level, message);
            }

            std::lock_guard lock(g_console_queue_mutex);

            if (g_console_queue_enabled)
            {
                if (g_console_queue.size() >= kConsoleQueueCapacity)
                {
                    g_console_queue.pop_front();
                }

                g_console_queue.push_back({ level, message, ticks });
            }
        }
    }
}

namespace Log
{
    void SetSink(Sink sink)
    {
        g_sink = sink;
    }

    void SetConsoleSink(Sink sink)
    {
        g_console_sink = sink;
    }

    void SetConsoleQueue(bool enabled)
    {
        std::lock_guard lock(g_console_queue_mutex);

        g_console_queue_enabled = enabled;
        g_console_queue.clear();
    }

    double GetElapsedSeconds()
    {
        return Clock::GetDelta(g_start_ticks, Clock::GetTicks()).ToSeconds();
    }

    bool PopConsoleMessage(Level& level, char* message, u32 capacity, double& seconds)
    {
        std::lock_guard lock(g_console_queue_mutex);

        if (g_console_queue.empty() || capacity == 0)
        {
            return false;
        }

        const ConsoleMessage& queued = g_console_queue.front();
        const size_t length = Math::Min(queued.text.size(), static_cast<size_t>(capacity - 1));

        level = queued.level;
        seconds = Clock::GetDelta(g_start_ticks, queued.ticks).ToSeconds();
        std::memcpy(message, queued.text.data(), length);
        message[length] = '\0';

        g_console_queue.pop_front();

        return true;
    }

    void Printf(const char* format, ...)
    {
        va_list arguments;
        va_start(arguments, format);
        PrintV(Level::Info, Sinks::Terminal, format, arguments);
        va_end(arguments);
    }

    void Printf(Sinks sinks, const char* format, ...)
    {
        va_list arguments;
        va_start(arguments, format);
        PrintV(Level::Info, sinks, format, arguments);
        va_end(arguments);
    }

    void Warning(const char* format, ...)
    {
        va_list arguments;
        va_start(arguments, format);
        PrintV(Level::Warning, Sinks::Terminal, format, arguments);
        va_end(arguments);
    }

    void Error(const char* format, ...)
    {
        va_list arguments;
        va_start(arguments, format);
        PrintV(Level::Error, Sinks::Terminal, format, arguments);
        va_end(arguments);
    }

    void EnsureFailed(const char* condition, const char* file, int line, const char* format, ...)
    {
        Error("[Ensure] %s failed at %s:%d\n", condition, file, line);

        if (format != nullptr)
        {
            va_list arguments;
            va_start(arguments, format);
            PrintV(Level::Error, Sinks::Terminal, format, arguments);
            va_end(arguments);
            Error("\n");
        }
    }
}
