#include "CookSession.h"

#include <format>
#include <fstream>
#include <utility>

#include <Log.h>

static constexpr size_t RecentLineCount = 10;

static std::filesystem::path ToPath(const std::string& text)
{
    return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(text.c_str()), text.size()));
}

static void Report(Log::Level level, const std::string& message)
{
    const Log::Sinks console = Log::Sinks::Console;

    switch (level)
    {
    case Log::Level::Info:
        Log::Printf(Log::Sinks::Terminal | console, "%s\n", message.c_str());
        break;
    case Log::Level::Warning:
        Log::Warning("%s\n", message.c_str());
        Log::Printf(console, "%s\n", message.c_str());
        break;
    case Log::Level::Error:
        Log::Error("%s\n", message.c_str());
        Log::Printf(console, "%s\n", message.c_str());
        break;
    }
}

static void ReportToConsole(const std::string& message)
{
    Log::Printf(Log::Sinks::Console, "%s\n", message.c_str());
}

static std::string FormatDiagnostic(const CookEvent& event)
{
    std::string text = "[Cook] ";

    if (!event.source.empty())
    {
        text += event.source;

        if (event.line != 0)
        {
            text += event.column != 0 ? std::format("({},{})", event.line, event.column) : std::format("({})", event.line);
        }

        text += ": ";
    }

    if (!event.code.empty())
    {
        text += event.code + ": ";
    }

    return text + event.message;
}

std::unique_ptr<CookSession> CookSession::Start(const std::filesystem::path& settings_path)
{
    std::ifstream file(settings_path);

    if (!file)
    {
        return nullptr;
    }

    std::vector<std::string> lines;

    for (std::string line; std::getline(file, line);)
    {
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }

        lines.push_back(std::move(line));
    }

    if (lines.size() < 7)
    {
        Log::Error("[Cook] %s has %zu lines, and the session needs at least 7\n", settings_path.string().c_str(), lines.size());
        return nullptr;
    }

    ProcessDesc desc;
    desc.executable = ToPath(lines[0]);
    desc.arguments = { "-m", "rocket", "AssetCompilationTool", "--source", lines[2], "--output", lines[3], "--cache", lines[4], "--target", lines[5] };

    if (!lines[6].empty())
    {
        desc.arguments.insert(desc.arguments.end(), { "--schema", lines[6] });
    }

    for (size_t index = 7; index < lines.size(); ++index)
    {
        if (!lines[index].empty())
        {
            desc.arguments.insert(desc.arguments.end(), { "--plugin-dir", lines[index] });
        }
    }

    desc.arguments.push_back("--watch");
    desc.environment = { { "PYTHONPATH", lines[1] }, { "PYTHONIOENCODING", "utf-8" } };
    desc.channel_variable = "ROCKET_COOK_CHANNEL";

    return std::unique_ptr<CookSession>(new CookSession(desc));
}

CookSession::CookSession(const ProcessDesc& desc)
    : process(desc)
{
}

void CookSession::Tick()
{
    const bool running = process.IsRunning();

    process.ReadChannel(events);

    CookEvent event;

    while (TakeCookEvent(events, event))
    {
        Handle(event);
    }

    ForwardOutput();

    if (!running && !exit_reported)
    {
        exit_reported = true;

        Report(Log::Level::Error, std::format("[Cook] The cook process exited with code {}", process.GetExitCode()));

        for (const std::string& line : recent_lines)
        {
            Report(Log::Level::Error, line);
        }
    }
}

u32 CookSession::GetFailureCount() const
{
    return static_cast<u32>(failing.size());
}

void CookSession::Handle(const CookEvent& event)
{
    if (event.type == CookEventType::Diagnostic)
    {
        Report(event.severity, FormatDiagnostic(event));
        return;
    }

    if (event.type != CookEventType::TaskFinished)
    {
        return;
    }

    if (event.failed)
    {
        failing.insert(event.source);
        return;
    }

    const bool recovered = failing.erase(event.source) > 0;

    if (!event.detail.empty())
    {
        ReportToConsole(std::format("[Cook] Cooked {} ({}, {:.2f} s)", event.source, event.detail, event.duration));

        if (recovered)
        {
            ReportToConsole(std::format("[Cook] {} recovered", event.source));
        }
    }
}

void CookSession::ForwardOutput()
{
    process.ReadOutput(pending_output);

    size_t start = 0;

    for (size_t newline = pending_output.find('\n'); newline != std::string::npos; newline = pending_output.find('\n', start))
    {
        std::string line = pending_output.substr(start, newline - start);
        start = newline + 1;

        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }

        Log::Printf("%s\n", line.c_str());

        recent_lines.push_back(std::move(line));

        if (recent_lines.size() > RecentLineCount)
        {
            recent_lines.pop_front();
        }
    }

    pending_output.erase(0, start);
}
