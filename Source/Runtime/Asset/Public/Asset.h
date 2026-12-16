#pragma once

#include <concepts>
#include <memory>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Hash.h>
#include <Jobs/Task.h>
#include <Log.h>

#include "AssetTypes.h"

// An asset type with bulk data declares what makes it usable once its payload is
// read, the way a component declares its Destroy. The hooks are members of the
// type, so every translation unit that loads it agrees they exist. OnLoaded is a
// task the load awaits on the main thread. It reads the bulk data into the memory
// of what uses it, such as the upload ring of Graphics, without the main thread
// waiting on the disk or the GPU, and it returns false when the data is not
// usable, which fails the load.
template<typename T>
inline constexpr bool has_asset_on_loaded = requires(T& asset, const BulkReader& bulk) { { T::OnLoaded(AssetId(), asset, bulk) } -> std::same_as<Task<bool>>; };

template<typename T>
inline constexpr bool has_asset_on_unloaded = requires { T::OnUnloaded(AssetId()); };

// A type whose loaded asset holds more than its own size, such as the bytes of an
// array, declares how much, so the stats count what the asset costs.
template<typename T>
inline constexpr bool has_asset_memory_size = requires(const T& asset) { { T::GetMemorySize(asset) } -> std::convertible_to<u64>; };

// Loads the assets of one type. The type declares the layout the cooked payload
// has, so no loader is written per type. A trivially copyable type is the
// payload itself, copied whole after the size it is checked against. Any other
// type has a Serialize, which is how Level and Script read
// their arrays. The type declares its header as AssetMagic and AssetVersion, and its
// name as AssetName.
template<typename T>
class AssetLoader final : public IAssetLoader
{
public:
    u32 GetMagic() const override
    {
        return T::AssetMagic;
    }

    u32 GetVersion() const override
    {
        return T::AssetVersion;
    }

    std::string_view GetName() const override
    {
        return T::AssetName;
    }

    u64 GetMemorySize(const void* payload) const override
    {
        const T& asset = *static_cast<const T*>(payload);

        if constexpr (has_asset_memory_size<T>)
        {
            return T::GetMemorySize(asset);
        }
        else
        {
            return sizeof(T);
        }
    }

    Task<const void*> Load(AssetId id, ArchiveReader& archive, const BulkReader& bulk) override
    {
        // The payload leaves the large data to the bulk section, so it is read
        // right here on the main thread, which the loader's assets belong to.
        T value;

        if (!Read(archive, value))
        {
            co_return nullptr;
        }

        Log::Printf("[Asset] Loaded %s on the CPU\n", bulk.path.c_str());

        if constexpr (has_asset_on_loaded<T>)
        {
            if (!co_await T::OnLoaded(id, value, bulk))
            {
                co_return nullptr;
            }
        }

        co_return &assets.insert_or_assign(id, std::move(value)).first->second;
    }

    void Unload(AssetId id) override
    {
        if constexpr (has_asset_on_unloaded<T>)
        {
            T::OnUnloaded(id);
        }

        assets.erase(id);
    }

private:
    static bool Read(ArchiveReader& archive, T& value)
    {
        SerializeAssetPayload(archive, value);

        return !archive.IsError();
    }

    std::unordered_map<AssetId, T> assets;
};

// The loader of a type. The typed calls check a loaded asset against it before
// handing the asset out as a T.
template<typename T>
IAssetLoader& GetAssetLoader()
{
    static AssetLoader<T> loader;
    return loader;
}

template<typename T>
struct AssetFuture;

// Owns the lifetime of every asset in the manifest. An asset loads on request,
// either within the call with Load or in the background with LoadAsync, along
// with the assets its cooked header depends on, and stays loaded until
// UnloadUnused finds nothing holding it. The assets the header names to stream,
// such as the bitmaps of a material, start loading with it but are not waited
// for, so they arrive after it.
//
// A load moves between threads as it goes: its file and its bulk data are read
// on a worker, and any upload runs on the GPU's transfer queue. Every other step
// runs on the main thread, which the manager belongs to: every call, every
// AssetRef and every coroutine awaiting a load runs there.
class AssetManager
{
public:
    static AssetManager& Get();

    // Makes the assets of a cooked type loadable, including as the dependency
    // of another asset, which names no type. Each module registers the types it
    // reads, such as AudioModule's AudioClip.
    template<typename T>
    void RegisterAsset()
    {
        RegisterLoader(GetAssetLoader<T>());
    }

    // The asset cooked at path, or an invalid handle when the manifest does not
    // list it. Never reads the asset.
    template<typename T>
    AssetHandle<T> Find(std::string_view path)
    {
        const AssetId id = HashName(path);

        return FindEntry(id) != nullptr ? AssetHandle<T>{ id } : AssetHandle<T>{};
    }

    template<typename T>
    AssetHandle<T> Load(std::string_view path)
    {
        return Load<T>(HashName(path));
    }

    // Loads the asset and its dependencies before returning. An asset already
    // loading in the background finishes that load here, which resumes the
    // coroutines of any other load that completes meanwhile. Returns an invalid
    // handle when the asset is not in the manifest, fails to load or is not a T.
    template<typename T>
    AssetHandle<T> Load(AssetId id)
    {
        return LoadEntry(id, GetAssetLoader<T>()) ? AssetHandle<T>{ id } : AssetHandle<T>{};
    }

    // Pins the asset if it is loaded as a T, and returns an empty ref otherwise.
    // Never loads.
    template<typename T>
    AssetRef<T> Get(AssetHandle<T> handle)
    {
        AssetEntry* entry = FindEntry(handle.id);

        if (entry == nullptr || entry->state != AssetState::Loaded || entry->loader != &GetAssetLoader<T>())
        {
            return AssetRef<T>();
        }

        return AssetRef<T>(entry);
    }

    // Starts loading the asset and its dependencies in the background, or joins
    // the load in progress. Awaiting the future resumes on the main thread with
    // the asset pinned, or with an empty ref when it failed to load.
    template<typename T>
    AssetFuture<T> LoadAsync(AssetHandle<T> handle)
    {
        AssetEntry* entry = FindEntry(handle.id);

        if (entry != nullptr)
        {
            StartLoad(*entry);
        }

        return AssetFuture<T>{ handle, entry };
    }

    // The functions below take no type, for the callers that only know an asset by
    // its path, such as the C bridge. The manager already knows the type of an asset
    // from its cooked header.
    //
    // The ID of the asset cooked at path, or InvalidAssetId when the manifest does
    // not list it. Never reads the asset.
    AssetId FindId(std::string_view path);

    // The name the asset is found by, as FindId takes it, or an empty name when the
    // manifest does not list the ID.
    std::string_view GetName(AssetId id);

    // Where the asset is in its load, or Unloaded for an ID the manifest does not
    // list, which Exists tells apart.
    bool Exists(AssetId id);
    AssetState GetState(AssetId id);

    // Loads the asset and its dependencies, whatever its type, before returning
    // (LoadNow) or in the background (LoadInBackground). LoadNow returns whether the
    // asset is loaded.
    bool LoadNow(AssetId id);
    void LoadInBackground(AssetId id);

    // Counts a pin on the asset, so UnloadUnused leaves it loaded as it does for an
    // AssetRef, and removes one. A pin can be taken before the asset loads. Each
    // Pin is matched by an Unpin before Shutdown.
    void Pin(AssetId id);
    void Unpin(AssetId id);

    // Unloads every loaded asset nothing pins, along with the dependencies only
    // those assets pinned.
    void UnloadUnused();

    // Reads a loaded asset again and replaces it in place. An asset whose new
    // file fails to load keeps the version it had.
    void Reload(AssetId id);

    // Broadcast with the ID after every successful reload of the asset. The ID has to
    // be in the manifest.
    MulticastDelegate<void(AssetId)>& OnReloaded(AssetId id);

    // How many loads and reloads of the asset have succeeded, or 0 for an ID the
    // manifest does not list.
    u32 GetRevision(AssetId id);

    // Reads the registry again, adds an entry for every asset it newly lists and updates
    // the records of the others. An entry is never removed, since refs and futures point at it.
    void Refresh();

    // Finishes the loads in flight and unloads every asset. The coroutines awaiting a
    // load have to have ended before this, and are not resumed.
    void Shutdown();

    // Mounts what rocket_compile_assets cooked beside the program: Assets.pak when the
    // program's configuration packs its assets, as ROCKET_ASSET_PACKAGE tells it, or else
    // the loose folder, which a compiler session cooks again as its sources change. The
    // program calls it once AssetModule is up, before anything loads.
    void MountCooked(bool package);

private:
    friend class AssetModule;

    void RegisterLoader(IAssetLoader& loader);

    // Reads the manifest through the source, which every load and reload then
    // reads its files from, and watches the directory the source names.
    void Mount(std::unique_ptr<IAssetSource> source);

    AssetEntry* FindEntry(AssetId id);

    bool LoadEntry(AssetId id, IAssetLoader& loader);
    // Starts the load, if the asset is not loading or loaded.
    void StartLoad(AssetEntry& entry);
    void Flush(AssetEntry& entry);

    Task<void> LoadAsset(AssetEntry& entry);
    void CompleteLoad(AssetEntry& entry, const void* payload);
    IAssetLoader* ReadHeader(ArchiveReader& archive, std::vector<AssetEntry*>& dependencies, std::vector<AssetEntry*>& streamed_dependencies);

    void UnloadAsset(AssetEntry& entry);

    std::unordered_map<AssetId, AssetEntry> entries;

    // The registered loaders by the magic of their format.
    std::unordered_map<u32, IAssetLoader*> loaders;

    std::unique_ptr<IAssetSource> asset_source;
};

// Awaits a LoadAsync. The awaiting coroutine resumes on the main thread, within
// the frame's pump of the main thread, once the asset and its dependencies have
// loaded.
template<typename T>
struct AssetFuture
{
    AssetHandle<T> handle;
    AssetEntry* entry;

    // The coroutine suspended on the load, while the entry holds it as a waiter.
    std::coroutine_handle<> waiter;

    // A coroutine whose frame ends before its load does is taken off the waiters,
    // so the entry never resumes a frame that is gone.
    ~AssetFuture()
    {
        if (waiter)
        {
            std::erase(entry->waiters, waiter);
        }
    }

    bool await_ready() const noexcept
    {
        // An asset the manifest does not list has nothing to wait for, and
        // resumes with an empty ref.
        return entry == nullptr || entry->state != AssetState::Loading;
    }

    void await_suspend(std::coroutine_handle<> coroutine)
    {
        waiter = coroutine;
        entry->waiters.push_back(coroutine);
    }

    AssetRef<T> await_resume()
    {
        waiter = nullptr;
        return AssetManager::Get().Get(handle);
    }
};

// Marks a function of the C bridge as exported from the program or library that holds it,
// so that the FFI of a script finds it by name in ffi.C, or a host of the game library calls it.
#ifndef ASSET_API
#if defined(_WIN32)
#define ASSET_API __declspec(dllexport)
#else
#define ASSET_API __attribute__((visibility("default")))
#endif
#endif

// The C bridge of the asset module, the functions the scripts call through ffi.C. They are
// defined in Asset.cpp. An asset is named by its path in the manifest and then by its ID, and
// the scripts hold the pins they take with Asset_Retain, which the VM lets go of as it shuts
// down. A script reads the state of a load it started, since a bridge function does not
// wait for one.
extern "C"
{
    // AssetManager::MountCooked, for the program, which reaches it through Game.dll when the
    // game is a shared library.
    ASSET_API void Asset_MountCooked(bool package);

    // LoadConfig, for the program, as Asset_MountCooked is.
    ASSET_API bool Asset_LoadConfig(const char* path);

    // UserConfig, for the scripts, such as an options menu, and for the program.
    ASSET_API void UserConfig_Load(const char* path);
    ASSET_API bool UserConfig_Set(const char* name, const char* value);
    ASSET_API void UserConfig_Remove(const char* name);
    ASSET_API bool UserConfig_Save();

    // 0 (InvalidAssetId) when the manifest does not list the path.
    ASSET_API uint64_t Asset_Find(const char* path);

    // 0 Unloaded, 1 Loading, 2 Loaded, 3 Failed, and 4 for an ID the manifest does not list.
    ASSET_API uint32_t Asset_GetState(uint64_t id);

    // Asset_Load returns whether the asset is loaded once it has. Asset_LoadAsync starts
    // the load and returns at once.
    ASSET_API bool Asset_Load(uint64_t id);
    ASSET_API void Asset_LoadAsync(uint64_t id);

    // Keeps the asset loaded until the matching Asset_Release. A release without a retain
    // is ignored.
    ASSET_API void Asset_Retain(uint64_t id);
    ASSET_API void Asset_Release(uint64_t id);
}

// Loads the config cooked at path, such as "Game/Config/Default.config", which sets the
// variables it names, then applies the command line's -cvar over them. The config stays
// loaded until shutdown, so editing its source sets them again. The program calls it once
// the cooked assets are mounted, before the modules that read the variables in their Init.
// Returns whether the config loaded.
bool LoadConfig(std::string_view path);

// The settings the user chose, such as in an options menu, kept as a Config in a file of their
// own, which wins over the cooked configs and loses to -cvar. Only what Set records is saved, so
// the console and -cvar change nothing in the file, and the cooked configs stay free to change.
namespace UserConfig
{
    // Reads the file, if there is one, and sets the variables it names. Save writes it back
    // there, such as GetUserDirectory("MyGame") / "User.config".
    void Load(const std::filesystem::path& path);

    // Sets the variable and records the value. Returns false when no variable is named so
    // or it does not take the value, which records nothing.
    bool Set(std::string_view name, std::string_view value);

    // Forgets the value, which gives the variable the one the cooked configs set back.
    void Remove(std::string_view name);

    SaveResult Save();
}

// Lets go of every pin Asset_Retain still holds. The VM calls it as it shuts down, ahead of
// the asset manager's own shutdown.
void ReleaseRetainedAssets();
