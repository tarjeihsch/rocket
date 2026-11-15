#pragma once

#include <coroutine>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Archive.h>
#include <BulkData.h>
#include <CoreTypes.h>
#include <Delegate.h>
#include <Jobs/Task.h>
#include <Utils/Time.h>

#include "AssetFormat.h"

// Names an asset without keeping it loaded. It is a plain ID, so it can live in
// a component and in the level image the component is copied from.
template<typename T>
struct AssetHandle
{
    AssetId id = InvalidAssetId;

    bool IsValid() const
    {
        return id != InvalidAssetId;
    }

    bool operator==(const AssetHandle&) const = default;
};

struct Mesh;
struct Bitmap;
struct Font;
struct Shader;
struct Level;
struct Material;
struct AudioClip;

using MeshHandle     = AssetHandle<Mesh>;
using BitmapHandle   = AssetHandle<Bitmap>;
using FontHandle     = AssetHandle<Font>;
using ShaderHandle   = AssetHandle<Shader>;
using LevelHandle    = AssetHandle<Level>;
using MaterialHandle = AssetHandle<Material>;
using AudioHandle    = AssetHandle<AudioClip>;

// Loads the assets of one cooked type, which the manager keeps by the magic in
// the header of the file. The cook tools turn source files into the layout
// the C++ type declares, so AssetLoader<T> is the only implementation. Every
// cooked file starts with the header the manager reads (magic, version, the size
// of the bulk section and dependencies), the loader reads the payload that
// follows it, and the type reads the bulk section the file ends with.
class IAssetLoader
{
public:
    virtual ~IAssetLoader() = default;

    // The magic and version in the header of the format. The manager picks the
    // loader of a file by its magic and refuses a file cooked with another
    // version.
    virtual u32 GetMagic() const = 0;
    virtual u32 GetVersion() const = 0;

    // The name of the type, which the stats and the logs call its assets by, and the
    // memory a loaded asset of it holds on the CPU.
    virtual std::string_view GetName() const = 0;
    virtual u64 GetMemorySize(const void* payload) const = 0;

    // Reads the payload and makes the asset usable: the loader keeps the payload,
    // and the type reads its bulk data into what uses it, such as Graphics, under
    // the same ID. The task resumes its awaiter on the main thread once the asset
    // is usable, its bulk data included. The archive and the bulk reader have to
    // outlive the task. Loading an ID that is already loaded replaces it in place.
    //
    // Returns where the asset lives, or nullptr when the payload is malformed,
    // in which case an asset already loaded under the ID is left as it was.
    virtual Task<const void*> Load(AssetId id, Archive& archive, const BulkReader& bulk) = 0;

    // Releases what Load made, CPU and GPU.
    virtual void Unload(AssetId id) = 0;
};

enum class AssetState : u8
{
    Unloaded,
    Loading,
    Loaded,
    Failed
};

// The manager's record of one asset in the registry. It lives from mount to
// shutdown, so AssetRef and AssetFuture can point at it while the asset itself
// loads, reloads and unloads.
struct AssetEntry
{
    // What the registry says of the asset. Its path names the asset in the log and
    // is what the scripts find it by.
    AssetRecord record;

    AssetState state = AssetState::Unloaded;

    // The loader of the format the cooked header names.
    IAssetLoader* loader = nullptr;

    // What the loader returned. Only valid while the asset is loaded.
    const void* payload = nullptr;

    // The live AssetRefs, plus the assets that depend on this one while they
    // are loading or loaded. UnloadUnused frees the asset once nothing holds it.
    u32 ref_count = 0;

    // The assets the cooked header names, each pinned while this one is loading
    // or loaded.
    std::vector<AssetEntry*> dependencies;

    // The assets the cooked header names to stream in. They are pinned and start
    // loading along with this one, which finishes without waiting for them.
    std::vector<AssetEntry*> streamed_dependencies;

    // The loads waiting for this one to finish as their dependency.
    std::vector<std::coroutine_handle<>> dependents;

    // The callers waiting for the load in progress through LoadAsync.
    std::vector<std::coroutine_handle<>> waiters;

    // How many loads and reloads have succeeded.
    u32 revision = 0;

    // What the last successful load read from disk, the file size in bytes, and what
    // the loaded asset holds on the CPU.
    u64 disk_size = 0;
    u64 memory_size = 0;

    // How long the last successful load took, from its start to its completion.
    Timespan load_time;

    // Broadcast with the ID of the asset after every successful reload.
    MulticastDelegate<void(AssetId)> on_reloaded;
};

// Pins a loaded asset and gives access to it: UnloadUnused leaves the asset
// loaded while any ref to it lives. The ref reads the asset through its entry,
// so it stays valid across a Reload.
//
// Like the rest of the asset API, a ref belongs to the main thread, and refs
// must be released before AssetManager::Shutdown.
template<typename T>
class AssetRef
{
public:
    AssetRef() = default;

    explicit AssetRef(AssetEntry* entry)
        : entry(entry)
    {
        ++entry->ref_count;
    }

    AssetRef(const AssetRef& other)
        : entry(other.entry)
    {
        if (entry != nullptr)
        {
            ++entry->ref_count;
        }
    }

    AssetRef(AssetRef&& other) noexcept
        : entry(std::exchange(other.entry, nullptr))
    {
    }

    ~AssetRef()
    {
        if (entry != nullptr)
        {
            --entry->ref_count;
        }
    }

    AssetRef& operator=(AssetRef other) noexcept
    {
        std::swap(entry, other.entry);
        return *this;
    }

    bool IsValid() const
    {
        return entry != nullptr;
    }

    const T& operator*() const
    {
        return *static_cast<const T*>(entry->payload);
    }

    const T* operator->() const
    {
        return static_cast<const T*>(entry->payload);
    }

private:
    AssetEntry* entry = nullptr;
};
