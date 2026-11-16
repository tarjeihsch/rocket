#include "AssetUtils.h"

#include <fstream>
#include <string_view>
#include <vector>

#include <Log.h>

static constexpr size_t RecentLineCount = 10;

static std::string_view SourceOf(std::string_view line, std::string_view prefix)
{
    return line.substr(prefix.size(), line.find(" (") - prefix.size());
}

std::unique_ptr<AssetCompilerSession> AssetCompilerSession::Start(const std::filesystem::path& settings_path)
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
        Log::Error("[AssetCompiler] %s has %zu lines, not at least 7\n", settings_path.string().c_str(), lines.size());
        return nullptr;
    }

    ProcessDesc desc;
    desc.executable = std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(lines[0].c_str())));
    desc.arguments = { "-m", "rocket", "AssetCompilationTool", "--source", lines[2], "--output", lines[3], "--cache", lines[4], "--target", lines[5], "--watch" };
    desc.environment = { { "PYTHONPATH", lines[1] }, { "PYTHONIOENCODING", "utf-8" }, { "PYTHONUNBUFFERED", "1" } };

    if (!lines[6].empty())
    {
        desc.arguments.insert(desc.arguments.end(), { "--schema", lines[6] });
    }

    for (size_t index = 7; index < lines.size(); ++index)
    {
        desc.arguments.insert(desc.arguments.end(), { "--plugin-dir", lines[index] });
    }

    return std::make_unique<AssetCompilerSession>(desc);
}

AssetCompilerSession::AssetCompilerSession(const ProcessDesc& desc)
    : process(desc)
{
}

void AssetCompilerSession::Tick()
{
    const bool running = process.IsRunning();

    process.ReadOutput(output);

    size_t start = 0;

    for (size_t end = output.find('\n'); end != std::string::npos; end = output.find('\n', start))
    {
        std::string line = output.substr(start, end - start);
        start = end + 1;

        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }

        Handle(line);

        recent_lines.push_back(std::move(line));

        if (recent_lines.size() > RecentLineCount)
        {
            recent_lines.pop_front();
        }
    }

    output.erase(0, start);

    if (!running && !exit_reported)
    {
        exit_reported = true;

        Log::Error("[AssetCompiler] The compiler exited with code %d\n", process.GetExitCode());
        Log::Printf(Log::Sinks::Console, "[AssetCompiler] The compiler exited with code %d\n", process.GetExitCode());

        for (const std::string& line : recent_lines)
        {
            Log::Printf(Log::Sinks::Console, "%s\n", line.c_str());
        }
    }
}

u32 AssetCompilerSession::GetFailureCount() const
{
    return static_cast<u32>(failing.size());
}

void AssetCompilerSession::Handle(const std::string& line)
{
    const std::string_view text = line;
    const bool error = text.find(": error ") != std::string_view::npos;
    const bool warning = !error && text.find(": warning ") != std::string_view::npos;
    const bool failed = text.starts_with("Failed ");
    const bool compiled = text.starts_with("Compiled ");

    if (error)
    {
        Log::Error("%s\n", line.c_str());
    }
    else if (warning)
    {
        Log::Warning("%s\n", line.c_str());
    }
    else
    {
        Log::Printf("%s\n", line.c_str());
    }

    if (failed)
    {
        failing.emplace(SourceOf(text, "Failed "));
    }

    const bool recovered = compiled && failing.erase(std::string(SourceOf(text, "Compiled "))) > 0;

    if (error || warning || failed || compiled)
    {
        Log::Printf(Log::Sinks::Console, "[AssetCompiler] %s%s\n", line.c_str(), recovered ? ", recovered" : "");
    }
}
