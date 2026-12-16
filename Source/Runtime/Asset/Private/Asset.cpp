#include "Asset.h"

#include <algorithm>
#include <Assertion.h>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

#include <Utils/DirectoryWatcher.h>
#include <Utils/Time.h>

#include <Archive.h>
#include <CommandLine.h>
#include <CVar.h>
#include <Jobs/JobSystem.h>
#include <Log.h>
#include <Module.h>
#include <Stats.h>
#include <TickScheduler.h>

#include "AssetUtils.h"

DECLARE_STAT_GROUP(Assets, "Assets");
DECLARE_COUNTER_STAT(LoadedAssets, "Loaded", Assets);
DECLARE_MEMORY_STAT(AssetMemory, "Memory", Assets);
DECLARE_COUNTER_STAT(AssetLoads, "Loads", Assets);
DECLARE_COUNTER_STAT(AssetReloads, "Reloads", Assets);
DECLARE_COUNTER_STAT(FailedCompilations, "Failed Compilations", Assets);

// A cooked file that changed is reloaded once it has been quiet for this long. An
// encoder writes a file in a burst of changes, and the reload should meet the end of it.
static constexpr Timespan HotReloadDelay(TICK_MS * 100);

// Reloads the assets whose cooked files change while the game runs.
static CVar<bool> CVarHotReload("asset_hot_reload", true);

// Runs the asset compiler beside the game, which recompiles the assets that change while it runs.
static CVar<bool> CVarAssetWatch("asset_watch", true);

static std::unique_ptr<AssetCompilerSession> s_compiler_session;

static constexpr AssetId ManifestId = HashName("Assets.manifest");

// Watches the directory the assets were cooked into, from the mount to the shutdown.
static std::unique_ptr<DirectoryWatcher> s_watcher;

// When each cooked file that changed last changed, by the ID of its asset.
static std::unordered_map<AssetId, u64> s_changes;

// Suspends a load until one of its dependencies has finished loading.
struct WaitForLoad
{
    AssetEntry& entry;

    bool await_ready() const noexcept
    {
        return entry.state != AssetState::Loading;
    }

    void await_suspend(std::coroutine_handle<> coroutine) const
    {
        entry.dependents.push_back(coroutine);
    }

    void await_resume() const noexcept
    {
    }
};

static bool AreLoaded(const std::vector<AssetEntry*>& dependencies)
{
    return std::ranges::all_of(dependencies, [](const AssetEntry* dependency)
    {
        return dependency->state == AssetState::Loaded;
    });
}

static void ReleaseDependencies(std::vector<AssetEntry*>& dependencies)
{
    for (AssetEntry* dependency : dependencies)
    {
        --dependency->ref_count;
    }

    dependencies.clear();
}

// The bulk reads of an entry's loads, which go to the asset source of its record.
class EntryBulkSource final : public IBulkSource
{
public:
    EntryBulkSource(IAssetSource& source, const AssetRecord& record)
        : source(source)
        , record(record)
    {
    }

    bool Read(u64 offset, void* destination, u64 size) const override
    {
        return source.Read(record, offset, destination, size);
    }

private:
    IAssetSource& source;
    const AssetRecord& record;
};

// The entry keeps the bulk source from its first load on, so a reader made for any of its
// loads stays valid while the entry lives.
static const IBulkSource& GetBulkSource(IAssetSource& source, AssetEntry& entry)
{
    if (entry.bulk_source == nullptr)
    {
        entry.bulk_source = std::make_unique<EntryBulkSource>(source, entry.record);
    }

    return *entry.bulk_source;
}

struct CookedFile
{
    // The file up to the bulk section it ends with, which its type reads on its own.
    std::vector<u8> data;

    u64 disk_size = 0;
};

// The header gives the size of the bulk section right after the magic and the
// version. A file that is missing or cut short reads as an empty or a payload that
// ends early, which the loader refuses.
static CookedFile LoadHeaderAndPayload(IAssetSource& source, const AssetRecord& record)
{
    CookedFile file;
    file.disk_size = source.GetSize(record);

    u64 bulk_size = 0;

    if (file.disk_size < sizeof(u32) * 2 + sizeof(bulk_size) || !source.Read(record, sizeof(u32) * 2, &bulk_size, sizeof(bulk_size)))
    {
        return {};
    }

    file.data.resize(file.disk_size - Math::Min(bulk_size, file.disk_size));

    if (!source.Read(record, 0, file.data.data(), file.data.size()))
    {
        return {};
    }

    return file;
}

static void RecordLoad(AssetEntry& entry, const void* payload, u64 disk_size, u64 start)
{
    ++entry.revision;
    entry.disk_size = disk_size;
    entry.memory_size = entry.loader->GetMemorySize(payload);
    entry.load_time = Clock::GetDelta(start, Clock::GetTicks());
}

AssetManager& AssetManager::Get()
{
    static AssetManager asset_manager;
    return asset_manager;
}

void AssetManager::RegisterLoader(IAssetLoader& loader)
{
    // The magic picks the loader of a file, so two loaders cannot share one.
    ensure(!loaders.contains(loader.GetMagic()));

    loaders.emplace(loader.GetMagic(), &loader);
}

void AssetManager::UnloadUnused()
{
    // Unloading an asset unpins its dependencies, which can leave them unused in
    // turn, so the passes repeat until one unloads nothing.
    bool unloaded = true;

    while (unloaded)
    {
        unloaded = false;

        for (auto& [id, entry] : entries)
        {
            if (entry.state == AssetState::Loaded && entry.ref_count == 0)
            {
                UnloadAsset(entry);
                unloaded = true;
            }
        }
    }
}

void AssetManager::Reload(AssetId id)
{
    AssetEntry* entry = FindEntry(id);

    // Only a loaded asset has something to replace. Any other reads its file
    // anew the next time it loads.
    if (entry == nullptr || entry->state != AssetState::Loaded)
    {
        return;
    }

    const u64 start = Clock::GetTicks();
    const CookedFile file = LoadHeaderAndPayload(*asset_source, entry->record);
    ArchiveReader reader(file.data);

    // The new dependencies are pinned before the old ones are released, so a
    // dependency both versions share stays loaded throughout.
    std::vector<AssetEntry*> dependencies;
    std::vector<AssetEntry*> streamed_dependencies;
    IAssetLoader* loader = ReadHeader(reader, dependencies, streamed_dependencies);
    const void* payload = nullptr;

    // The refs to the asset read it as the type it was, so the new file has to
    // keep the format.
    if (loader == entry->loader)
    {
        for (AssetEntry* dependency : dependencies)
        {
            StartLoad(*dependency);
        }

        for (AssetEntry* dependency : streamed_dependencies)
        {
            StartLoad(*dependency);
        }

        for (AssetEntry* dependency : dependencies)
        {
            Flush(*dependency);
        }

        if (AreLoaded(dependencies))
        {
            const BulkReader bulk{ entry->record.path, file.data.size(), GetBulkSource(*asset_source, *entry) };
            payload = RunBlocking(loader->Load(id, reader, bulk), JobLane::Main);
        }
    }

    if (payload == nullptr)
    {
        Log::Error("[Asset] Failed to reload %s, keeping the version already loaded\n", entry->record.path.c_str());
        ReleaseDependencies(dependencies);
        ReleaseDependencies(streamed_dependencies);
        return;
    }

    entry->payload = payload;
    RecordLoad(*entry, payload, file.disk_size, start);

    ReleaseDependencies(entry->dependencies);
    ReleaseDependencies(entry->streamed_dependencies);
    entry->dependencies = std::move(dependencies);
    entry->streamed_dependencies = std::move(streamed_dependencies);

    ADD_COUNTER_STAT(AssetReloads, 1);

    entry->on_reloaded.Broadcast(id);
}

void AssetManager::Refresh()
{
    AssetRegistry registry;

    if (asset_source == nullptr || !asset_source->ReadRegistry(registry))
    {
        return;
    }

    for (AssetRecord& record : registry.records)
    {
        const auto [entry, inserted] = entries.try_emplace(record.id);
        AssetRecord& stored = entry->second.record;

        if (inserted)
        {
            stored = std::move(record);
            continue;
        }

        // The path stays as it is, since a load in flight reads it on a worker.
        stored.type = record.type;
        stored.size = record.size;
        stored.content_hash = record.content_hash;
        stored.dependencies = std::move(record.dependencies);
        stored.streamed_dependencies = std::move(record.streamed_dependencies);
    }
}

void AssetManager::Shutdown()
{
    s_watcher.reset();
    s_changes.clear();

    // The loads in flight are finished rather than dropped. Each can be partway
    // through its file, its bulk data or its upload, and an upload can only be
    // let go once the GPU is done with it. The coroutines awaiting a load have
    // ended by now, as their owners shut down before the asset manager does.
    for (auto& [id, entry] : entries)
    {
        Flush(entry);
    }

    for (auto& [id, entry] : entries)
    {
        if (entry.state == AssetState::Loaded)
        {
            entry.loader->Unload(id);
        }
    }

    entries.clear();
    loaders.clear();
    asset_source.reset();
}

void AssetManager::Mount(std::unique_ptr<IAssetSource> source)
{
    AssetRegistry registry;

    if (!source->ReadRegistry(registry))
    {
        return;
    }

    // SaveRegistry refuses two paths with the same ID, so every record has
    // an entry of its own.
    for (AssetRecord& record : registry.records)
    {
        entries[record.id].record = std::move(record);
    }

    asset_source = std::move(source);

    const std::filesystem::path watch_directory = asset_source->GetWatchDirectory();

    if (!watch_directory.empty())
    {
        s_watcher = std::make_unique<DirectoryWatcher>(watch_directory);
    }
}

AssetEntry* AssetManager::FindEntry(AssetId id)
{
    const auto existing = entries.find(id);

    return existing != entries.end() ? &existing->second : nullptr;
}

std::string_view AssetManager::GetName(AssetId id)
{
    const AssetEntry* entry = FindEntry(id);

    return entry != nullptr ? std::string_view(entry->record.path) : std::string_view();
}

MulticastDelegate<void(AssetId)>& AssetManager::OnReloaded(AssetId id)
{
    AssetEntry* entry = FindEntry(id);
    ensure(entry != nullptr, "%016llx is not in the manifest", id);

    return entry->on_reloaded;
}

u32 AssetManager::GetRevision(AssetId id)
{
    const AssetEntry* entry = FindEntry(id);

    return entry != nullptr ? entry->revision : 0;
}

AssetId AssetManager::FindId(std::string_view path)
{
    const AssetId id = HashName(path);

    return FindEntry(id) != nullptr ? id : InvalidAssetId;
}

bool AssetManager::Exists(AssetId id)
{
    return FindEntry(id) != nullptr;
}

AssetState AssetManager::GetState(AssetId id)
{
    const AssetEntry* entry = FindEntry(id);

    return entry != nullptr ? entry->state : AssetState::Unloaded;
}

bool AssetManager::LoadNow(AssetId id)
{
    AssetEntry* entry = FindEntry(id);

    if (entry == nullptr)
    {
        Log::Error("[Asset] %016llx is not in the manifest\n", id);
        return false;
    }

    StartLoad(*entry);
    Flush(*entry);

    return entry->state == AssetState::Loaded;
}

void AssetManager::LoadInBackground(AssetId id)
{
    AssetEntry* entry = FindEntry(id);

    if (entry == nullptr)
    {
        Log::Error("[Asset] %016llx is not in the manifest\n", id);
        return;
    }

    StartLoad(*entry);
}

void AssetManager::Pin(AssetId id)
{
    if (AssetEntry* entry = FindEntry(id))
    {
        ++entry->ref_count;
    }
}

void AssetManager::Unpin(AssetId id)
{
    AssetEntry* entry = FindEntry(id);

    if (entry != nullptr && entry->ref_count > 0)
    {
        --entry->ref_count;
    }
}

bool AssetManager::LoadEntry(AssetId id, IAssetLoader& loader)
{
    AssetEntry* entry = FindEntry(id);

    if (entry == nullptr)
    {
        Log::Error("[Asset] %016llx is not in the manifest\n", id);
        return false;
    }

    StartLoad(*entry);
    Flush(*entry);

    // A load that failed has already said why.
    if (entry->state != AssetState::Loaded)
    {
        return false;
    }

    if (entry->loader != &loader)
    {
        Log::Error("[Asset] %s is not the type it was loaded as\n", entry->record.path.c_str());
        return false;
    }

    return true;
}

void AssetManager::StartLoad(AssetEntry& entry)
{
    // A load that failed is tried again, so an asset fixed on disk loads on the
    // next request.
    if (entry.state == AssetState::Unloaded || entry.state == AssetState::Failed)
    {
        entry.state = AssetState::Loading;
        Spawn(LoadAsset(entry));
    }
}

void AssetManager::Flush(AssetEntry& entry)
{
    // The steps of a load are jobs, so this thread runs jobs while it waits for the
    // load to finish. SaveRegistry refuses dependency cycles, which would leave
    // loads waiting on each other instead.
    JobSystem::Get().HelpUntil([](const void* context)
    {
        return static_cast<const AssetEntry*>(context)->state != AssetState::Loading;
    }, &entry);
}

Task<void> AssetManager::LoadAsset(AssetEntry& entry)
{
    const u64 start = Clock::GetTicks();

    // Spawned on the worker lane, so the header and payload are read off the main thread.
    const CookedFile file = LoadHeaderAndPayload(*asset_source, entry.record);

    co_await JobHop(JobLane::Main);

    ArchiveReader reader(file.data);

    entry.loader = ReadHeader(reader, entry.dependencies, entry.streamed_dependencies);

    if (entry.loader == nullptr)
    {
        CompleteLoad(entry, nullptr);
        co_return;
    }

    // Every dependency is requested before the first is awaited, so their reads
    // queue up together. The streamed dependencies are not awaited.
    for (AssetEntry* dependency : entry.dependencies)
    {
        StartLoad(*dependency);
    }

    for (AssetEntry* dependency : entry.streamed_dependencies)
    {
        StartLoad(*dependency);
    }

    for (AssetEntry* dependency : entry.dependencies)
    {
        co_await WaitForLoad{ *dependency };
    }

    // The bulk section starts where the read of the file stopped.
    const BulkReader bulk{ entry.record.path, file.data.size(), GetBulkSource(*asset_source, entry) };

    // An asset refers to its dependencies, so one that failed fails it too.
    const void* payload = AreLoaded(entry.dependencies) ? co_await entry.loader->Load(entry.record.id, reader, bulk) : nullptr;

    if (payload != nullptr)
    {
        RecordLoad(entry, payload, file.disk_size, start);
    }

    CompleteLoad(entry, payload);
}

void AssetManager::CompleteLoad(AssetEntry& entry, const void* payload)
{
    entry.payload = payload;
    entry.state = payload != nullptr ? AssetState::Loaded : AssetState::Failed;

    if (entry.state == AssetState::Failed)
    {
        Log::Error("[Asset] Failed to load %s\n", entry.record.path.c_str());
        ReleaseDependencies(entry.dependencies);
        ReleaseDependencies(entry.streamed_dependencies);
    }
    else
    {
        ADD_COUNTER_STAT(AssetLoads, 1);
    }

    // A coroutine resumed here can start loads of its own, so the lists are taken
    // before any of them resumes.
    const std::vector<std::coroutine_handle<>> dependents = std::exchange(entry.dependents, {});
    const std::vector<std::coroutine_handle<>> waiters = std::exchange(entry.waiters, {});

    for (std::coroutine_handle<> dependent : dependents)
    {
        dependent.resume();
    }

    for (std::coroutine_handle<> waiter : waiters)
    {
        waiter.resume();
    }
}

IAssetLoader* AssetManager::ReadHeader(ArchiveReader& archive, std::vector<AssetEntry*>& dependencies, std::vector<AssetEntry*>& streamed_dependencies)
{
    AssetHeader header;
    archive >> header;

    const auto loader = loaders.find(header.magic);

    // A file cooked while the game runs can name an asset the registry has not listed yet.
    const auto is_listed = [this](AssetId id)
    {
        return entries.contains(id);
    };

    if (loader == loaders.end() || header.version != loader->second->GetVersion() || archive.IsError()
        || !std::ranges::all_of(header.dependencies, is_listed) || !std::ranges::all_of(header.streamed_dependencies, is_listed))
    {
        return nullptr;
    }

    // A dependency is pinned before it starts loading, so UnloadUnused cannot
    // free it while this asset still waits on the others. SaveRegistry
    // refuses a dependency that was not cooked, so the manifest lists each one.
    for (AssetId dependency_id : header.dependencies)
    {
        AssetEntry& dependency = entries.at(dependency_id);
        ++dependency.ref_count;

        dependencies.push_back(&dependency);
    }

    for (AssetId streamed_id : header.streamed_dependencies)
    {
        AssetEntry& dependency = entries.at(streamed_id);
        ++dependency.ref_count;

        streamed_dependencies.push_back(&dependency);
    }

    return loader->second;
}

void AssetManager::UnloadAsset(AssetEntry& entry)
{
    entry.loader->Unload(entry.record.id);

    entry.payload = nullptr;
    entry.state = AssetState::Unloaded;

    ReleaseDependencies(entry.dependencies);
    ReleaseDependencies(entry.streamed_dependencies);
}

// Reloads the loaded assets whose cooked files changed, once the cooked folder as a whole
// has been quiet. The cook writes the registry after the assets of a batch, so waiting for
// the whole batch lets an asset that refers to one cooked beside it find it in the registry.
static void TickHotReload(float delta_time)
{
    // A manifest that did not mount leaves no watcher, and no assets to reload.
    if (s_watcher == nullptr)
    {
        return;
    }

    const u64 now = Clock::GetTicks();

    // The watcher is emptied whether reloading is on or not, so changes do not pile up.
    for (const std::string& path : s_watcher->TakeChanges())
    {
        s_changes[HashName(path)] = now;
    }

    const bool settled = std::ranges::all_of(s_changes, [now](const auto& change)
    {
        return Clock::GetDelta(change.second, now) >= HotReloadDelay;
    });

    if (s_changes.empty() || !settled)
    {
        return;
    }

    if (s_changes.erase(ManifestId) != 0)
    {
        AssetManager::Get().Refresh();
    }

    // A file that is no asset, or an asset that is not loaded, has nothing to replace.
    if (CVarHotReload.Get())
    {
        for (const auto& [id, time] : s_changes)
        {
            AssetManager::Get().Reload(id);
        }
    }

    s_changes.clear();
}

static void TickCompilerSession(float delta_time)
{
    s_compiler_session->Tick();
}

void AssetManager::MountCooked(bool package)
{
    const std::filesystem::path program_directory = CommandLine::GetProgramPath().parent_path();

    if (package)
    {
        Mount(std::make_unique<PackageAssetSource>(program_directory / ASSET_PACKAGE));
        return;
    }

    Mount(std::make_unique<LooseAssetSource>(program_directory / ASSET_DIR));

    if (CVarAssetWatch.Get())
    {
        s_compiler_session = AssetCompilerSession::Start(program_directory / "AssetCompilerSession.txt");
    }

    if (s_compiler_session != nullptr)
    {
        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 11, "AssetCompilerSession", TickCompilerSession);
    }
}

// The configs LoadConfig pinned, which the module lets go of as it shuts down.
static std::vector<AssetId> s_configs;

// The settings UserConfig records, and the file they are read from and saved to.
static Config s_user_config;
static std::filesystem::path s_user_config_path;

static void ApplyConfig(const Config& config, std::string_view source)
{
    for (const ConfigEntry& entry : config.entries)
    {
        CVarBase* var = CVarBase::Find(entry.name);

        if (var == nullptr)
        {
            Log::Warning("[Config] %.*s: no variable is named %s\n", static_cast<int>(source.size()), source.data(), entry.name.c_str());
        }
        else if (!var->SetString(entry.value))
        {
            Log::Warning("[Config] %.*s: %s does not take '%s'\n", static_cast<int>(source.size()), source.data(), entry.name.c_str(), entry.value.c_str());
        }
    }
}

Task<bool> Config::OnLoaded(AssetId id, const Config& config, const BulkReader& bulk)
{
    ApplyConfig(config, bulk.path);
    ApplyConfig(s_user_config, s_user_config_path.string());
    CVarBase::ApplyCommandLine();

    co_return true;
}

void UserConfig::Load(const std::filesystem::path& path)
{
    std::error_code error;

    s_user_config_path = path;
    s_user_config.entries.clear();

    if (std::filesystem::exists(path, error) && !LoadAsset(path, s_user_config))
    {
        Log::Warning("[Config] %s cannot be read, so the user's settings start over\n", path.string().c_str());
        s_user_config.entries.clear();
    }

    ApplyConfig(s_user_config, path.string());
    CVarBase::ApplyCommandLine();
}

bool UserConfig::Set(std::string_view name, std::string_view value)
{
    CVarBase* var = CVarBase::Find(name);

    if (var == nullptr || !var->SetString(value))
    {
        return false;
    }

    const auto recorded = std::ranges::find_if(s_user_config.entries, [&](const ConfigEntry& entry)
    {
        return CVarBase::Find(entry.name) == var;
    });

    if (recorded != s_user_config.entries.end())
    {
        recorded->value = value;
    }
    else
    {
        s_user_config.entries.push_back({ var->GetName(), std::string(value) });
    }

    return true;
}

void UserConfig::Remove(std::string_view name)
{
    CVarBase* var = CVarBase::Find(name);

    if (var == nullptr)
    {
        return;
    }

    std::erase_if(s_user_config.entries, [&](const ConfigEntry& entry)
    {
        return CVarBase::Find(entry.name) == var;
    });

    var->Reset();

    for (const AssetId id : s_configs)
    {
        const AssetRef<Config> config = AssetManager::Get().Get(AssetHandle<Config>{ id });

        if (!config.IsValid())
        {
            continue;
        }

        for (const ConfigEntry& entry : config->entries)
        {
            if (CVarBase::Find(entry.name) == var)
            {
                var->SetString(entry.value);
            }
        }
    }

    CVarBase::ApplyCommandLine();
}

SaveResult UserConfig::Save()
{
    if (s_user_config_path.empty())
    {
        Log::Warning("[Config] UserConfig::Save needs UserConfig::Load first, which names the file\n");
        return SaveResult::Failed;
    }

    return SaveAsset(s_user_config_path, s_user_config);
}

bool LoadConfig(std::string_view path)
{
    AssetManager& asset_manager = AssetManager::Get();
    const AssetHandle<Config> config = asset_manager.Load<Config>(path);

    if (!config.IsValid())
    {
        Log::Warning("[Config] %.*s did not load\n", static_cast<int>(path.size()), path.data());
        return false;
    }

    asset_manager.Pin(config.id);
    s_configs.push_back(config.id);

    return true;
}

class AssetModule final : public IModule
{
public:
    using IModule::IModule;

#if STATS_ENABLED
    static void TickStats(float delta_time)
    {
        if (!StatGroup_Assets.IsEnabled())
        {
            return;
        }

        u32 loaded = 0;
        u64 memory = 0;

        for (const auto& [id, entry] : AssetManager::Get().entries)
        {
            if (entry.state == AssetState::Loaded)
            {
                ++loaded;
                memory += entry.memory_size;
            }
        }

        ADD_COUNTER_STAT(LoadedAssets, static_cast<i32>(loaded));
        SET_MEMORY_STAT(AssetMemory, memory);
        ADD_COUNTER_STAT(FailedCompilations, s_compiler_session != nullptr ? static_cast<i32>(s_compiler_session->GetFailureCount()) : 0);
    }

    static void FillTable(StatTableWriter& writer)
    {
        static std::vector<const AssetEntry*> loaded;

        loaded.clear();

        for (const auto& [id, entry] : AssetManager::Get().entries)
        {
            if (entry.state == AssetState::Loaded)
            {
                loaded.push_back(&entry);
            }
        }

        std::ranges::sort(loaded, [](const AssetEntry* a, const AssetEntry* b)
        {
            return a->memory_size != b->memory_size ? a->memory_size > b->memory_size : a->record.path < b->record.path;
        });

        for (const AssetEntry* entry : loaded)
        {
            const std::string_view path = entry->record.path;
            writer.Text(path.substr(0, path.rfind('.')));
            writer.Text(entry->loader->GetName());
            writer.Number(static_cast<double>(entry->disk_size));
            writer.Number(static_cast<double>(entry->memory_size));
            writer.Number(entry->ref_count);
            writer.Number(entry->revision);
            writer.Number(entry->load_time.ToMilliseconds());
            writer.Number(static_cast<double>(entry->dependencies.size() + entry->streamed_dependencies.size()));
            writer.EndRow();
        }
    }
#endif

    void Init() override
    {
        AssetManager::Get().RegisterAsset<Config>();

        // After the coroutines of the loads have been pumped, so a reload does not
        // start in the middle of one.
        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 12, "AssetHotReload", TickHotReload);

#if STATS_ENABLED
        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 13, "AssetStats", TickStats);
#endif
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("AssetCompilerSession");
        TickScheduler::Unregister("AssetHotReload");

#if STATS_ENABLED
        TickScheduler::Unregister("AssetStats");
#endif

        s_compiler_session.reset();

        for (const AssetId config : s_configs)
        {
            AssetManager::Get().Unpin(config);
        }

        s_configs.clear();

        AssetManager::Get().Shutdown();
    }
};

#if STATS_ENABLED
static constexpr StatColumn AssetColumns[] =
{
    { "Name", StatColumnType::Text },
    { "Type", StatColumnType::Text },
    { "Size", StatColumnType::Bytes },
    { "Memory", StatColumnType::Bytes },
    { "Refs", StatColumnType::Integer },
    { "Revision", StatColumnType::Integer },
    { "Load", StatColumnType::Duration },
    { "Deps", StatColumnType::Integer },
};
#endif

DECLARE_TABLE_STAT(AssetTable, "Loaded Assets", Assets, AssetColumns, AssetModule::FillTable);

DECLARE_MODULE(AssetModule);

// The pins the scripts hold, by the ID of the asset and how many of them.
static std::unordered_map<AssetId, u32> s_retained;

void ReleaseRetainedAssets()
{
    for (const auto& [id, count] : s_retained)
    {
        for (u32 pin = 0; pin < count; ++pin)
        {
            AssetManager::Get().Unpin(id);
        }
    }

    s_retained.clear();
}

extern "C"
{
    ASSET_API void Asset_MountCooked(bool package)
    {
        AssetManager::Get().MountCooked(package);
    }

    ASSET_API bool Asset_LoadConfig(const char* path)
    {
        return LoadConfig(path);
    }

    ASSET_API void UserConfig_Load(const char* path)
    {
        UserConfig::Load(path);
    }

    ASSET_API bool UserConfig_Set(const char* name, const char* value)
    {
        return UserConfig::Set(name, value);
    }

    ASSET_API void UserConfig_Remove(const char* name)
    {
        UserConfig::Remove(name);
    }

    ASSET_API bool UserConfig_Save()
    {
        return UserConfig::Save() != SaveResult::Failed;
    }

    ASSET_API uint64_t Asset_Find(const char* path)
    {
        return AssetManager::Get().FindId(path);
    }

    ASSET_API uint32_t Asset_GetState(uint64_t id)
    {
        AssetManager& asset_manager = AssetManager::Get();

        return asset_manager.Exists(id) ? static_cast<uint32_t>(asset_manager.GetState(id)) : 4;
    }

    ASSET_API bool Asset_Load(uint64_t id)
    {
        return AssetManager::Get().LoadNow(id);
    }

    ASSET_API void Asset_LoadAsync(uint64_t id)
    {
        AssetManager::Get().LoadInBackground(id);
    }

    ASSET_API void Asset_Retain(uint64_t id)
    {
        if (AssetManager::Get().Exists(id))
        {
            AssetManager::Get().Pin(id);
            ++s_retained[id];
        }
    }

    ASSET_API void Asset_Release(uint64_t id)
    {
        const auto retained = s_retained.find(id);

        if (retained == s_retained.end())
        {
            return;
        }

        AssetManager::Get().Unpin(id);

        if (--retained->second == 0)
        {
            s_retained.erase(retained);
        }
    }
}
