#pragma once

#include <filesystem>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <Utils/File.h>

#include "AssetCompilerTypes.h"

namespace AssetCompiler
{
    // Compiles every source under the mounts that changed since the last cook into the
    // cooked folder, removes what no source cooks any more, and writes Assets.manifest,
    // then the package when the settings name one. Reports each diagnostic and each
    // compiled source on stderr as it goes.
    CookResult Cook(const CookSettings& settings);

    // Cooks, then cooks again whenever a file under a mount changes, until the process ends.
    void Watch(const CookSettings& settings);

    // The writers of the cooked files. Each refuses an asset the runtime could not load, and
    // returns Unchanged when the file already holds the same bytes.
    SaveResult WriteBitmap(const std::filesystem::path& path, Bitmap& bitmap, std::span<const u8> texels, const Links& links, std::string& error);
    SaveResult WriteFont(const std::filesystem::path& path, Font& font, const Links& links, std::string& error);
    SaveResult WriteSpriteSheet(const std::filesystem::path& path, SpriteSheet& sheet, const Links& links, std::string& error);
    SaveResult WriteShader(const std::filesystem::path& path, Shader& shader, const Links& links, std::string& error);
    SaveResult WriteAudioClip(const std::filesystem::path& path, const AudioClipDesc& clip, const Links& links, std::string& error);
    SaveResult WriteScript(const std::filesystem::path& path, Script& script, const Links& links, std::string& error);
    SaveResult WriteLevel(const std::filesystem::path& path, u32 max_actors, u32 actor_count, std::span<const ECS::ImageComponent> components, const Links& links, std::string& error);

    // Packs Assets.manifest and the cooked files it lists into one file, compressed in
    // blocks as AssetPackageIndex lays them out, which PackageAssetSource reads.
    SaveResult SavePackage(const std::filesystem::path& directory, const std::filesystem::path& package, std::string& error);

    // The readers of the sources. Each throws a CompilationError for a source it cannot read.
    JsonDocument ParseJson(std::span<const u8> data, const std::filesystem::path& path);
    Image DecodeImage(std::span<const u8> data);
    Wav ReadWav(std::span<const u8> data);
    Schema ReadSchema(const std::filesystem::path& path);

    // Fills the color of the transparent pixels from the opaque ones around them, so filtering
    // and compressing never pull in the color of empty space.
    void BleedImage(Image& image);

    Rules LoadRules(const std::filesystem::path& root, const std::set<std::string, std::less<>>& sections);
    bool MatchGlob(std::string_view path, std::string_view pattern);

    // Overrides the fields with the settings the rules set for the path.
    void ResolveSettings(const Rules& rules, std::string_view path, std::string_view section, std::span<const SettingField> fields);

    // Why a source with the old key compiles again under the new one, and what changed,
    // such as the dependency, or nothing when the keys agree.
    std::optional<std::pair<Reason, std::string>> Explain(const CacheKey* old_key, const CacheKey& new_key);
}
