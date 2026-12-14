#include "AssetUtils.h"

#include <algorithm>
#include <format>
#include <fstream>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <AssetTypes.h>
#include <Hash.h>
#include <Log.h>
#include <Utils/File.h>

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

    // The compiler, then the arguments of the cook the build ran.
    if (lines.empty())
    {
        Log::Error("[AssetCompiler] %s is empty, not the compiler and its arguments\n", settings_path.string().c_str());
        return nullptr;
    }

    ProcessDesc desc;
    desc.executable = std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(lines[0].c_str())));
    desc.arguments.assign(lines.begin() + 1, lines.end());
    desc.arguments.push_back("--watch");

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

enum class VisitState : u8
{
    Unvisited,
    Visiting,
    Done
};

// Paths in the manifest are UTF-8, whatever the code page of the system.
static std::filesystem::path GetCookedPath(const std::filesystem::path& directory, const std::string& path)
{
    return directory / std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(path.c_str())));
}

static std::string ToUtf8(const std::filesystem::path& path)
{
    const std::u8string text = path.u8string();

    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

static bool ReadRecord(const std::filesystem::path& directory, const std::string& path, AssetRecord& record)
{
    std::vector<u8> data;

    if (!TryLoadFile(GetCookedPath(directory, path), data))
    {
        return false;
    }

    AssetHeader header;
    ArchiveReader reader(data);
    reader >> header;

    if (reader.IsError())
    {
        return false;
    }

    record = { HashName(path), header.magic, data.size(), HashBytes(data), path, std::move(header.dependencies), std::move(header.streamed_dependencies) };

    return true;
}

static const AssetRecord* FindCycle(std::span<const AssetRecord> records, const std::unordered_map<AssetId, size_t>& indices, std::vector<VisitState>& states, size_t index)
{
    if (states[index] != VisitState::Unvisited)
    {
        return states[index] == VisitState::Visiting ? &records[index] : nullptr;
    }

    states[index] = VisitState::Visiting;

    for (const std::vector<AssetId>* links : { &records[index].dependencies, &records[index].streamed_dependencies })
    {
        for (const AssetId dependency : *links)
        {
            if (const AssetRecord* cycle = FindCycle(records, indices, states, indices.at(dependency)))
            {
                return cycle;
            }
        }
    }

    states[index] = VisitState::Done;

    return nullptr;
}

static std::string Validate(std::span<const AssetRecord> records)
{
    std::unordered_map<AssetId, size_t> indices;

    for (size_t index = 0; index < records.size(); ++index)
    {
        const auto [existing, inserted] = indices.emplace(records[index].id, index);

        if (!inserted)
        {
            return std::format("{} and {} hash to the same ID", records[existing->second].path, records[index].path);
        }
    }

    for (const AssetRecord& record : records)
    {
        for (const std::vector<AssetId>* links : { &record.dependencies, &record.streamed_dependencies })
        {
            for (const AssetId dependency : *links)
            {
                if (!indices.contains(dependency))
                {
                    return std::format("{} depends on {:016x}, which was not cooked", record.path, dependency);
                }
            }
        }
    }

    std::vector<VisitState> states(records.size(), VisitState::Unvisited);

    for (size_t index = 0; index < records.size(); ++index)
    {
        if (const AssetRecord* cycle = FindCycle(records, indices, states, index))
        {
            return std::format("{} depends on itself", cycle->path);
        }
    }

    return {};
}

SaveResult SaveRegistry(const std::filesystem::path& directory, std::span<const std::string> paths, std::string& error)
{
    AssetRegistry registry;
    registry.records.resize(paths.size());

    for (size_t index = 0; index < paths.size(); ++index)
    {
        if (!ReadRecord(directory, paths[index], registry.records[index]))
        {
            error = std::format("{} is not a readable cooked asset", paths[index]);
            return SaveResult::Failed;
        }
    }

    std::ranges::sort(registry.records, {}, &AssetRecord::path);

    error = Validate(registry.records);

    if (!error.empty())
    {
        return SaveResult::Failed;
    }

    std::vector<u8> data;
    ArchiveWriter writer(data);
    writer << registry;
    writer.Finish();

    const SaveResult result = SaveFileAtomic(directory / "Assets.manifest", data);

    if (result == SaveResult::Failed)
    {
        error = std::format("failed to write {}/Assets.manifest", ToUtf8(directory));
    }

    return result;
}
