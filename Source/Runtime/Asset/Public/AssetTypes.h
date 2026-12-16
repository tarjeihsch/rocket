#pragma once

#include <coroutine>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#include <Archive.h>
#include <BulkData.h>
#include <CoreTypes.h>
#include <Delegate.h>
#include <Jobs/Task.h>
#include <Utils/File.h>
#include <Utils/Time.h>


// An asset is named by HashName of its cooked path under Assets/, which starts with
// the mount it was cooked from, such as "Game/Models/Cube.model". The cooking tools
// hash the same path, so a cooked level refers to an asset by the ID the runtime
// loads it under, and Graphics keeps the GPU half of an asset under that same ID.
using AssetId = u64;

inline constexpr AssetId InvalidAssetId = 0;

struct AssetHeader
{
    u32 magic = 0;
    u32 version = 0;
    u64 bulk_size = 0;
    std::vector<AssetId> dependencies;
    std::vector<AssetId> streamed_dependencies;

    static void Serialize(auto& archive, auto& header)
    {
        archive.Serialize(header.magic);
        archive.Serialize(header.version);
        archive.Serialize(header.bulk_size);
        archive.Serialize(header.dependencies);
        archive.Serialize(header.streamed_dependencies);
    }
};

struct AssetRecord
{
    AssetId id = InvalidAssetId;
    u32 type = 0;
    u64 size = 0;
    u64 content_hash = 0;
    std::string path;
    std::vector<AssetId> dependencies;
    std::vector<AssetId> streamed_dependencies;

    static void Serialize(auto& archive, auto& record)
    {
        archive.Serialize(record.id);
        archive.Serialize(record.type);
        archive.Serialize(record.size);
        archive.Serialize(record.content_hash);
        archive.Serialize(record.path);
        archive.Serialize(record.dependencies);
        archive.Serialize(record.streamed_dependencies);
    }
};

struct AssetRegistry
{
    static constexpr u32 Magic = 0x54464E4Du;
    static constexpr u32 Version = 3;

    std::vector<AssetRecord> records;

    static void Serialize(auto& archive, auto& registry)
    {
        u32 magic = Magic;
        u32 version = Version;
        archive.Serialize(magic);
        archive.Serialize(version);

        if (archive.Check(magic == Magic && version == Version))
        {
            archive.Serialize(registry.records);
        }
    }
};

// What Assets.pak holds before its blocks. Each file of the registry is stored in its
// order as blocks of BlockSize, the last one shorter, which are compressed one by one so
// a read of a range decompresses only the blocks it touches. A block that compression
// does not shrink is stored as it is, which its stored size equal to its own tells.
struct AssetPackageIndex
{
    static constexpr u32 Magic = 0x4B434150u;
    static constexpr u32 Version = 2;
    static constexpr u64 BlockSize = 64 * 1024;

    AssetRegistry registry;
    std::vector<u32> block_sizes;

    static void Serialize(auto& archive, auto& index)
    {
        u32 magic = Magic;
        u32 version = Version;
        archive.Serialize(magic);
        archive.Serialize(version);

        if (archive.Check(magic == Magic && version == Version))
        {
            archive.Serialize(index.registry);
            archive.Serialize(index.block_sizes);
        }
    }
};

// The payload of a cooked asset, which follows its header. A trivially copyable type is
// the payload itself, after the size it is checked against. Its size comes first, the way
// a component set in a level image is guarded, so a payload cooked against another layout
// is refused instead of misread. Any other type has a Serialize.
template<typename T>
void SerializeAssetPayload(auto& archive, T& asset)
{
    if constexpr (std::is_trivially_copyable_v<T> && !Serializable<std::remove_const_t<T>>)
    {
        u64 size = sizeof(T);
        archive.Serialize(size);

        if (archive.Check(size == sizeof(T)))
        {
            archive.Serialize(asset, Encoding::Raw{});
        }
    }
    else
    {
        archive.Serialize(asset);
    }
}

// The assets a cooked asset needs loaded before it, and the ones it streams while in use.
struct Links
{
    std::vector<AssetId> dependencies;
    std::vector<AssetId> streamed_dependencies;
};

// Writes a cooked asset: its header, its payload, then its bulk data. The file is replaced
// whole, so a reader never meets it half written, and left alone when it holds the same bytes.
template<typename T>
SaveResult SaveAsset(const std::filesystem::path& path, T& asset, const Links& links = {}, std::span<const u8> bulk = {})
{
    AssetHeader header;
    header.magic = T::AssetMagic;
    header.version = T::AssetVersion;
    header.bulk_size = bulk.size();
    header.dependencies = links.dependencies;
    header.streamed_dependencies = links.streamed_dependencies;

    std::vector<u8> data;
    ArchiveWriter writer(data);
    writer << header;
    SerializeAssetPayload(writer, asset);
    writer.Finish();
    data.insert(data.end(), bulk.begin(), bulk.end());

    return SaveFileAtomic(path, data);
}

// Reads the header and payload of a file SaveAsset wrote, refusing one of another type or
// version. Returns whether it read the asset.
template<typename T>
bool LoadAsset(const std::filesystem::path& path, T& asset)
{
    std::vector<u8> data;

    if (!TryLoadFile(path, data))
    {
        return false;
    }

    ArchiveReader reader(data);
    AssetHeader header;
    reader >> header;

    if (!reader.Check(header.magic == T::AssetMagic && header.version == T::AssetVersion))
    {
        return false;
    }

    SerializeAssetPayload(reader, asset);

    return !reader.IsError();
}

// Indexes the cooked files under the directory in Assets.manifest, each with the ID, type,
// size, hash and links its header gives. Refuses two paths with one ID, a dependency that
// was not cooked and a dependency cycle, which the runtime would meet as the wrong asset or
// a load that never finishes.
SaveResult SaveRegistry(const std::filesystem::path& directory, std::span<const std::string> paths, std::string& error);

// Where the cooked files of the manifest come from: the loose folder a build cooks
// into, or a package of them. The manager reads every asset through one, and the
// bulk reads of its loads go to the same one.
class IAssetSource
{
public:
    virtual ~IAssetSource() = default;

    virtual bool ReadRegistry(AssetRegistry& registry) = 0;

    // Both are called from any thread. The size is what the file is now, which a file
    // cooked again changes before the registry is read again, and 0 for a file that is
    // missing. Read returns whether it filled the destination.
    virtual u64 GetSize(const AssetRecord& record) = 0;
    virtual bool Read(const AssetRecord& record, u64 offset, void* destination, u64 size) = 0;

    // The directory whose changes mean a cooked file changed, or an empty path for a
    // source whose files never do.
    virtual std::filesystem::path GetWatchDirectory() const = 0;
};

// The cooked folder as a build leaves it: Assets.manifest and the files it lists,
// by their paths under the root.
class LooseAssetSource final : public IAssetSource
{
public:
    explicit LooseAssetSource(std::filesystem::path root);

    bool ReadRegistry(AssetRegistry& registry) override;
    u64 GetSize(const AssetRecord& record) override;
    bool Read(const AssetRecord& record, u64 offset, void* destination, u64 size) override;
    std::filesystem::path GetWatchDirectory() const override;

private:
    std::filesystem::path root;
};

// The cooked folder packed into one file, as a Dist build ships it: the size of its
// AssetPackageIndex, the index, and the blocks of the files it lists.
class PackageAssetSource final : public IAssetSource
{
public:
    explicit PackageAssetSource(std::filesystem::path path);

    bool ReadRegistry(AssetRegistry& registry) override;
    u64 GetSize(const AssetRecord& record) override;
    bool Read(const AssetRecord& record, u64 offset, void* destination, u64 size) override;
    std::filesystem::path GetWatchDirectory() const override;

private:
    std::filesystem::path path;

    // Where each block starts in the file, and one past the last, and the first block of each file.
    std::vector<u64> block_offsets;
    std::unordered_map<AssetId, u64> first_blocks;
};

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

struct Bitmap;
struct Font;
struct Shader;
struct Level;
struct AudioClip;

using BitmapHandle   = AssetHandle<Bitmap>;
using FontHandle     = AssetHandle<Font>;
using ShaderHandle   = AssetHandle<Shader>;
using LevelHandle    = AssetHandle<Level>;
using AudioHandle    = AssetHandle<AudioClip>;

// A setting of a config: the variable it names and its value, as the text CVarBase::SetString reads.
struct ConfigEntry
{
    std::string name;
    std::string value;

    static void Serialize(auto& archive, auto& entry)
    {
        archive.Serialize(entry.name);
        archive.Serialize(entry.value);
    }
};

// A configuration file, cooked from a .config.json with the configs it extends folded in.
// Loading it sets the variables it names, and so does every reload of it.
struct Config
{
    // 'CNFG' read as a little-endian u32.
    static constexpr u32 AssetMagic = 0x47464E43u;
    static constexpr u32 AssetVersion = 1;
    static constexpr std::string_view AssetName = "Config";

    std::vector<ConfigEntry> entries;

    static void Serialize(auto& archive, auto& config)
    {
        archive.Serialize(config.entries);
    }

    static Task<bool> OnLoaded(AssetId id, const Config& config, const BulkReader& bulk);
};

// Loads the assets of one cooked type, which the manager keeps by the magic in
// the header of the file. The asset compiler turns source files into the layout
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
    virtual Task<const void*> Load(AssetId id, ArchiveReader& archive, const BulkReader& bulk) = 0;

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

    // Where the bulk reads of the asset's loads go. It lives as long as the entry, so a
    // type that streams its bulk data reads on through the reader its load was given.
    std::unique_ptr<IBulkSource> bulk_source;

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
