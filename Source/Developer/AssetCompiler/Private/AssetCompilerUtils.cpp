#include "AssetCompilerUtils.h"

#include <algorithm>
#include <format>
#include <unordered_map>

#include <Hash.h>

namespace AssetCompiler
{
    enum class VisitState : u8
    {
        Unvisited,
        Visiting,
        Done
    };

    static std::filesystem::path GetCookedPath(const std::filesystem::path& directory, const std::string& path)
    {
        return directory / std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(path.c_str())));
    }

    static bool ReadRecord(const std::filesystem::path& directory, const std::string& path, AssetRecord& record)
    {
        std::vector<u8> data;

        if (!TryLoadFile(GetCookedPath(directory, path), data))
        {
            return false;
        }

        AssetHeader header;
        MemoryReader reader(data);
        reader << header;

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
        MemoryWriter writer(data);
        writer << registry;

        const SaveResult result = SaveFileAtomic(directory / "Assets.manifest", data);

        if (result == SaveResult::Failed)
        {
            error = std::format("failed to write {}/Assets.manifest", directory.string());
        }

        return result;
    }

    SaveResult SavePackage(const std::filesystem::path& directory, const std::filesystem::path& package, std::string& error)
    {
        std::vector<u8> manifest;

        if (!TryLoadFile(directory / "Assets.manifest", manifest))
        {
            error = std::format("failed to read {}/Assets.manifest", directory.string());
            return SaveResult::Failed;
        }

        AssetRegistry registry;
        MemoryReader reader(manifest);
        reader << registry;

        if (reader.IsError())
        {
            error = std::format("{}/Assets.manifest is not a manifest of this build", directory.string());
            return SaveResult::Failed;
        }

        // The size of the manifest leads it, and the cooked files follow it in its order,
        // so the offset of a file is where the sizes of those before it end.
        std::vector<u8> data;
        MemoryWriter writer(data);
        u64 manifest_size = manifest.size();
        writer << manifest_size;
        writer.Serialize(manifest.data(), manifest.size());

        for (const AssetRecord& record : registry.records)
        {
            std::vector<u8> file;

            if (!TryLoadFile(GetCookedPath(directory, record.path), file) || file.size() != record.size)
            {
                error = std::format("{} changed since Assets.manifest was written", record.path);
                return SaveResult::Failed;
            }

            writer.Serialize(file.data(), file.size());
        }

        const SaveResult result = SaveFileAtomic(package, data);

        if (result == SaveResult::Failed)
        {
            error = std::format("failed to write {}", package.string());
        }

        return result;
    }
}
