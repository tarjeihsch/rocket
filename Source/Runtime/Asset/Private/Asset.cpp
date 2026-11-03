#include "Asset.h"

#include <algorithm>
#include <Assertion.h>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

#include <Utils/DirectoryWatcher.h>
#include <Utils/File.h>
#include <Utils/Time.h>

#include <Archive.h>
#include <CommandLine.h>
#include <CVar.h>
#include <GraphicsTypes.h>
#include <Jobs/JobSystem.h>
#include <Log.h>
#include <Module.h>
#include <TickScheduler.h>

// The index of cooked assets ManifestEncoder.py writes next to them.
static constexpr const char* ManifestPath = ASSET_DIR "Assets.manifest";

// A cooked file that changed is reloaded once it has been quiet for this long. An
// encoder writes a file in a burst of changes, and the reload should meet the end of it.
static constexpr Timespan HotReloadDelay(TICK_MS * 100);

// Reloads the assets whose cooked files change while the game runs.
static CVar<bool> CVarHotReload("asset_hot_reload", true);

// Watches the directory the assets were cooked into, from the mount to the shutdown.
static std::unique_ptr<DirectoryWatcher> s_watcher;

// When each cooked file that changed last changed, by the ID of its asset.
static std::unordered_map<AssetId, u64> s_changes;

// 'MNFT' read as a little-endian u32.
static constexpr u32 ManifestMagic = 0x54464E4Du;
static constexpr u32 ManifestVersion = 1;

struct ManifestRecord
{
    AssetId id = InvalidAssetId;
    std::string path;

    friend Archive& operator<<(Archive& archive, ManifestRecord& record)
    {
        archive << record.id << record.path;
        return archive;
    }
};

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

// Reads a cooked asset up to the bulk section it ends with, which its type reads
// on its own. The header gives the size of the section right after the magic and
// the version. A file cut short reads as a payload that ends early, which the
// loader refuses.
static std::vector<u8> LoadHeaderAndPayload(const char* path)
{
    std::FILE* file = std::fopen(path, "rb");
    ensure(file != nullptr, "Failed to load file %s", path);

    std::fseek(file, 0, SEEK_END);
    const u64 file_size = static_cast<u64>(std::ftell(file));

    u64 bulk_size = 0;
    std::fseek(file, static_cast<long>(sizeof(u32) * 2), SEEK_SET);
    std::fread(&bulk_size, sizeof(bulk_size), 1, file);

    std::vector<u8> data(file_size - std::min<u64>(bulk_size, file_size));
    std::fseek(file, 0, SEEK_SET);
    std::fread(data.data(), 1, data.size(), file);
    std::fclose(file);

    return data;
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

    std::vector<u8> data = LoadHeaderAndPayload(entry->path.c_str());
    MemoryReader reader(data);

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
            const BulkReader bulk{ entry->path, data.size() };
            payload = RunBlocking(loader->Load(id, reader, bulk), JobLane::Main);
        }
    }

    if (payload == nullptr)
    {
        Log::Error("[Asset] Failed to reload %s, keeping the version already loaded\n", entry->path.c_str());
        ReleaseDependencies(dependencies);
        ReleaseDependencies(streamed_dependencies);
        return;
    }

    entry->payload = payload;

    ReleaseDependencies(entry->dependencies);
    ReleaseDependencies(entry->streamed_dependencies);
    entry->dependencies = std::move(dependencies);
    entry->streamed_dependencies = std::move(streamed_dependencies);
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
}

void AssetManager::Mount()
{
    const std::filesystem::path manifest_path = CommandLine::GetProgramPath().parent_path() / ManifestPath;

    std::vector<u8> manifest_data = LoadFile(manifest_path.string().c_str());
    MemoryReader reader(manifest_data);

    u32 magic = 0;
    u32 version = 0;
    reader << magic << version;

    if (magic != ManifestMagic || version != ManifestVersion)
    {
        Log::Error("[Asset] %s was not cooked for this build\n", manifest_path.string().c_str());
        return;
    }

    std::vector<ManifestRecord> records;
    reader << records;

    if (reader.IsError())
    {
        Log::Error("[Asset] %s is truncated\n", manifest_path.string().c_str());
        return;
    }

    // ManifestEncoder.py refuses two paths with the same ID, so every record has
    // an entry of its own.
    const std::filesystem::path root = manifest_path.parent_path();

    for (const ManifestRecord& record : records)
    {
        AssetEntry& entry = entries[record.id];
        entry.id = record.id;
        entry.name = record.path;
        entry.path = (root / record.path).string();
    }

    s_watcher = std::make_unique<DirectoryWatcher>(root);
}

AssetEntry* AssetManager::FindEntry(AssetId id)
{
    const auto existing = entries.find(id);

    return existing != entries.end() ? &existing->second : nullptr;
}

std::string_view AssetManager::GetName(AssetId id)
{
    const AssetEntry* entry = FindEntry(id);

    return entry != nullptr ? std::string_view(entry->name) : std::string_view();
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
        Log::Error("[Asset] %s is not the type it was loaded as\n", entry->path.c_str());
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
    // load to finish. ManifestEncoder.py refuses dependency cycles, which would leave
    // loads waiting on each other instead.
    JobSystem::Get().HelpUntil([](const void* context)
    {
        return static_cast<const AssetEntry*>(context)->state != AssetState::Loading;
    }, &entry);
}

Task<void> AssetManager::LoadAsset(AssetEntry& entry)
{
    // Spawned on the worker lane, so the header and payload are read off the main thread.
    std::vector<u8> data = LoadHeaderAndPayload(entry.path.c_str());

    co_await JobHop(JobLane::Main);

    MemoryReader reader(data);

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
    const BulkReader bulk{ entry.path, data.size() };

    // An asset refers to its dependencies, so one that failed fails it too.
    CompleteLoad(entry, AreLoaded(entry.dependencies) ? co_await entry.loader->Load(entry.id, reader, bulk) : nullptr);
}

void AssetManager::CompleteLoad(AssetEntry& entry, const void* payload)
{
    entry.payload = payload;
    entry.state = payload != nullptr ? AssetState::Loaded : AssetState::Failed;

    if (entry.state == AssetState::Failed)
    {
        Log::Error("[Asset] Failed to load %s\n", entry.path.c_str());
        ReleaseDependencies(entry.dependencies);
        ReleaseDependencies(entry.streamed_dependencies);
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

IAssetLoader* AssetManager::ReadHeader(Archive& archive, std::vector<AssetEntry*>& dependencies, std::vector<AssetEntry*>& streamed_dependencies)
{
    // The size of the bulk section is only needed to read the file without it.
    u32 magic = 0;
    u32 version = 0;
    u64 bulk_size = 0;
    archive << magic << version << bulk_size;

    const auto loader = loaders.find(magic);

    if (loader == loaders.end() || version != loader->second->GetVersion())
    {
        return nullptr;
    }

    std::vector<AssetId> dependency_ids;
    std::vector<AssetId> streamed_ids;
    archive << dependency_ids << streamed_ids;

    if (archive.IsError())
    {
        return nullptr;
    }

    // A dependency is pinned before it starts loading, so UnloadUnused cannot
    // free it while this asset still waits on the others. ManifestEncoder.py
    // refuses a dependency that was not cooked, so the manifest lists each one.
    for (AssetId dependency_id : dependency_ids)
    {
        AssetEntry& dependency = entries.at(dependency_id);
        ++dependency.ref_count;

        dependencies.push_back(&dependency);
    }

    for (AssetId streamed_id : streamed_ids)
    {
        AssetEntry& dependency = entries.at(streamed_id);
        ++dependency.ref_count;

        streamed_dependencies.push_back(&dependency);
    }

    return loader->second;
}

void AssetManager::UnloadAsset(AssetEntry& entry)
{
    entry.loader->Unload(entry.id);

    entry.payload = nullptr;
    entry.state = AssetState::Unloaded;

    ReleaseDependencies(entry.dependencies);
    ReleaseDependencies(entry.streamed_dependencies);
}

// Reloads the loaded assets whose cooked files changed and have stayed quiet.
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

    for (auto change = s_changes.begin(); change != s_changes.end();)
    {
        if (Clock::GetDelta(change->second, now) < HotReloadDelay)
        {
            ++change;
            continue;
        }

        // A file that is no asset, or an asset that is not loaded, has nothing to replace.
        if (CVarHotReload.Get())
        {
            AssetManager::Get().Reload(change->first);
        }

        change = s_changes.erase(change);
    }
}

class AssetModule final : public IModule
{
public:
    std::string_view GetName() const override
    {
        return "AssetModule";
    }

    void Init() override
    {
        AssetManager& asset_manager = AssetManager::Get();

        asset_manager.RegisterAsset<Mesh>();
        asset_manager.RegisterAsset<Bitmap>();
        asset_manager.RegisterAsset<Font>();
        asset_manager.RegisterAsset<Material>();
        asset_manager.Mount();

        // After the coroutines of the loads have been pumped, so a reload does not
        // start in the middle of one.
        TickScheduler::Register(TickScheduler::Stage::PreSimulation, 12, "AssetHotReload", TickHotReload);
    }

    void Shutdown() override
    {
        TickScheduler::Unregister("AssetHotReload");

        AssetManager::Get().Shutdown();
    }
};

IModule* GetAssetModule()
{
    static AssetModule module;
    return &module;
}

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
