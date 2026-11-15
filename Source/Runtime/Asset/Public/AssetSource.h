#pragma once

#include <filesystem>

#include <CoreTypes.h>

#include "AssetFormat.h"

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
