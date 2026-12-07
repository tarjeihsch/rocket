#pragma once

#include <array>
#include <exception>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <AssetTypes.h>
#include <AudioTypes.h>
#include <ECSTypes.h>
#include <GraphicsTypes.h>
#include <RenderingTypes.h>
#include <UITypes.h>
#include <VMTypes.h>

namespace AssetCompiler
{
    enum class Severity : u8
    {
        Info,
        Warning,
        Error
    };

    // A line and column of 0 point at the file as a whole.
    struct SourceLocation
    {
        std::filesystem::path file;
        u32 line = 0;
        u32 column = 0;
    };

    // The code names the kind of problem: CK1 references, CK2 sources and settings, CK3
    // external tools, CK4 writing an asset, CK5 the cooked folder and CK9 the cook itself.
    struct Diagnostic
    {
        Severity severity = Severity::Error;
        std::string code;
        std::string message;
        std::optional<SourceLocation> location;
    };

    // What a compiler or a reader throws when a source cannot be cooked.
    class CompilationError : public std::exception
    {
    public:
        explicit CompilationError(std::vector<Diagnostic> diagnostics);

        const char* what() const noexcept override;

        std::vector<Diagnostic> diagnostics;

    private:
        std::string message;
    };

    CompilationError Fail(std::string code, std::string message, std::optional<SourceLocation> location = {});

    enum class AssetKind : u8
    {
        Bitmap,
        Material,
        Mesh,
        Font,
        Level,
        Script,
        Shader,
        AudioClip
    };

    struct AssetKindInfo
    {
        AssetKind kind;
        std::string_view name;
        std::string_view extension;
        u32 version;
    };

    // The extension of a cooked file names the kind of asset it holds.
    inline constexpr AssetKindInfo AssetKinds[] =
    {
        { AssetKind::Bitmap, ::Bitmap::AssetName, ".bitmap", ::Bitmap::AssetVersion },
        { AssetKind::Material, ::Material::AssetName, ".material", ::Material::AssetVersion },
        { AssetKind::Mesh, ::Mesh::AssetName, ".model", ::Mesh::AssetVersion },
        { AssetKind::Font, ::Font::AssetName, ".font", ::Font::AssetVersion },
        { AssetKind::Level, ::Level::AssetName, ".level", ::Level::AssetVersion },
        { AssetKind::Script, ::Script::AssetName, ".script", ::Script::AssetVersion },
        { AssetKind::Shader, ::Shader::AssetName, ".shader", ::Shader::AssetVersion },
        { AssetKind::AudioClip, ::AudioClip::AssetName, ".audio", ::AudioClip::AssetVersion }
    };

    struct Target
    {
        std::string_view name;
        std::string_view shader_format;
        bool development;
    };

    inline constexpr Target Targets[] =
    {
        { "Windows-Vulkan-Development", "spirv", true },
        { "Windows-Vulkan-Shipping", "spirv", false }
    };

    inline constexpr std::string_view DefaultTarget = "Windows-Vulkan-Development";

    // Why a source was compiled again, in the order the cache key is compared in.
    enum class Reason : u8
    {
        New,
        TargetChanged,
        CompilerChanged,
        FormatChanged,
        ToolChanged,
        SettingsChanged,
        SourceChanged,
        DependencyChanged,
        OutputMissing,
        ReferenceChanged,
        Forced
    };

    enum class Status : u8
    {
        Compiled,
        UpToDate,
        Unchanged,
        Failed
    };

    // The vertices and indices of a mesh, with the submeshes that draw ranges of the indices
    // and the material slots they name. The writer computes the bounds.
    struct MeshDesc
    {
        std::vector<Vertex> vertices;
        std::vector<u32> indices;
        std::vector<Submesh> submeshes;
        std::vector<MaterialSlot> material_slots;
    };

    // The samples are interleaved by channel.
    struct AudioClipDesc
    {
        u32 sample_rate = 0;
        u32 channel_count = 0;
        AudioCompression compression = AudioCompression::None;
        std::vector<i16> samples;
    };

    // A JSON value and where it starts. An object keeps its keys in order, and the last of
    // two equal keys wins.
    struct JsonNode
    {
        enum class Type : u8
        {
            Null,
            Boolean,
            Integer,
            Number,
            String,
            Array,
            Object
        };

        Type type = Type::Null;
        bool boolean = false;
        i64 integer = 0;
        double number = 0.0;
        std::string string;

        // The elements of an array, or the values of an object under the keys.
        std::vector<JsonNode> items;
        std::vector<std::string> keys;

        u32 line = 0;
        u32 column = 0;

        bool IsNumber() const;
        double AsNumber() const;
        const JsonNode* Find(std::string_view key) const;
    };

    struct JsonDocument
    {
        std::filesystem::path path;
        JsonNode root;

        SourceLocation Locate(const JsonNode& node) const;
        CompilationError Fail(std::string code, std::string message, const JsonNode& node) const;
    };

    // A glTF binary: its JSON chunk and its binary chunk.
    struct Glb
    {
        std::filesystem::path path;
        JsonNode json;
        std::vector<u8> binary;
    };

    // The rows of a glTF accessor as doubles, normalized when the accessor is.
    struct GlbArray
    {
        u32 width = 0;
        std::vector<double> values;

        u32 GetCount() const
        {
            return width != 0 ? static_cast<u32>(values.size() / width) : 0;
        }

        const double* operator[](u32 row) const
        {
            return values.data() + static_cast<size_t>(row) * width;
        }
    };

    using Matrix4d = std::array<std::array<double, 4>, 4>;

    struct GlbSceneNode
    {
        const JsonNode* node;
        Matrix4d world;
    };

    // Four bytes per pixel, rows top first.
    struct Image
    {
        u32 width = 0;
        u32 height = 0;
        std::vector<u8> pixels;
    };

    struct Wav
    {
        u32 sample_rate = 0;
        u32 channel_count = 0;

        // 16 bits per sample, interleaved by channel.
        std::vector<i16> samples;
    };

    // The AssetRules.json of a mount: the globs of the roots the game loads first, and the
    // rules, each of which sets settings of the sections it names for the paths its 'match'
    // glob matches. A later rule wins over an earlier one.
    struct Rules
    {
        std::shared_ptr<const JsonDocument> document;
        std::vector<std::string> roots;
        std::vector<const JsonNode*> rules;
    };

    // A setting a rule can override, and the value it overrides.
    struct SettingField
    {
        std::string_view name;
        std::variant<std::string*, bool*, std::vector<std::string>*> value;
    };

    struct OutputRecord
    {
        std::string path;
        u64 size = 0;
        std::string digest;
    };

    // Everything a compilation depends on. The source is compiled again when any of it
    // changes.
    struct CacheKey
    {
        std::string source;
        std::map<std::string, std::string> dependencies;
        std::string settings;
        std::string compiler;
        std::map<std::string, std::string> formats;
        std::map<std::string, std::string> tools;
        std::string target;
    };

    struct CacheRecord
    {
        CacheKey key;
        std::vector<OutputRecord> outputs;
        std::vector<std::string> references;
        std::vector<Diagnostic> diagnostics;
    };

    struct TaskRecord
    {
        std::string source;
        std::string compiler;
        Status status = Status::Compiled;
        std::optional<Reason> reason;
        std::string detail;
        double duration = 0.0;
        double tool_duration = 0.0;
        std::vector<OutputRecord> outputs;
        std::vector<std::string> references;
        std::vector<Diagnostic> diagnostics;
    };

    // A source root, whose assets are cooked under its name.
    struct Mount
    {
        std::string name;
        std::filesystem::path root;
    };

    struct CookSettings
    {
        std::vector<Mount> mounts;

        // The cooked folder, which holds the cooked files and Assets.manifest.
        std::filesystem::path output;

        // The folder of the cache and CompilationReport.json.
        std::filesystem::path cache;

        // The file the cooked folder is packed into, or empty to leave it loose.
        std::filesystem::path package;

        // The component schema the game exported, which levels are compiled against.
        std::filesystem::path schema;

        // Where texconv, slangc and msdf-atlas-gen are.
        std::filesystem::path tools;

        std::string target = std::string(DefaultTarget);

        // Parallel compilations, or 0 for one per hardware thread.
        u32 jobs = 0;

        // Compiles every source, whether it changed or not.
        bool force = false;
    };

    struct CookResult
    {
        bool succeeded = false;
        std::vector<TaskRecord> records;
    };
}
