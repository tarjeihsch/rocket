#pragma once

#include <filesystem>
#include <format>
#include <functional>
#include <initializer_list>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <Archive.h>
#include <AssetTypes.h>
#include <Utils/File.h>

#include "AssetCompiler.h"

namespace AssetCompiler
{
    const AssetKindInfo& GetAssetKindInfo(AssetKind kind);
    const AssetKindInfo* FindAssetKind(std::string_view path);

    // Paths in the cook are UTF-8, whatever the code page of the system.
    std::filesystem::path ToPath(std::string_view text);
    std::string ToUtf8(const std::filesystem::path& path);

    // The path with forward slashes, as the cook names files.
    std::string ToGenericUtf8(const std::filesystem::path& path);

    // A hex digest of the bytes, which the cache compares to tell a changed file.
    std::string Digest(std::span<const u8> data);
    std::vector<u8> ReadSource(const std::filesystem::path& path);

    // The JSON of the rule settings for the path, keys sorted, so equal settings fingerprint the same.
    std::string FingerprintSettings(const Rules& rules, std::string_view path, std::string_view section);

    std::string QuoteJson(std::string_view text);

    // What a JSON source needs to hold, failing for the file when it does not.
    const JsonNode& GetMember(const JsonNode& node, std::string_view key, const std::filesystem::path& file);
    const JsonNode& GetItem(const JsonNode& node, i64 index, const std::filesystem::path& file);
    i64 GetInteger(const JsonNode& node, std::string_view key, const std::filesystem::path& file);
    double GetNumber(const JsonNode* node, double fallback);

    // A program in the tools folder, the digest of it and the libraries it loads, and how its
    // diagnostics read, so a failing run reports them as diagnostics of their own.
    struct ExternalTool
    {
        std::string name;
        std::filesystem::path executable;
        std::string digest;
        bool slang_diagnostics = false;
    };

    // A cooked file a compiler declares it writes.
    struct Output
    {
        std::string path;
        AssetKind kind;

        auto operator<=>(const Output&) const = default;
    };

    // A source to compile: its file, the mount it is under, its path in the mount with
    // forward slashes, and its cooked path without the extension of the compiler's pattern.
    struct CompilationTask
    {
        std::filesystem::path source;
        std::string mount;
        std::string relative;
        std::string stem;

        std::string GetName() const { return mount + "/" + relative; }
    };

    class CompilationContext;

    // A kind of source. The longest pattern that ends a file name picks its compiler, and
    // a companion is a file a compiler reads beside a source but never compiles alone.
    struct Compiler
    {
        std::string_view name;
        u32 version = 1;
        std::vector<std::string_view> patterns;
        std::vector<std::string_view> companions;

        // The section of AssetRules.json its settings are in, if it has any.
        std::string_view section;
        std::vector<std::string_view> tools;

        std::vector<Output> (*outputs)(const CompilationTask& task);
        void (*compile)(const CompilationTask& task, CompilationContext& context);
    };

    std::span<const Compiler> GetCompilers();

    // Rocket compiles the assets of its own modules. A project compiles its own types with a
    // compiler program of its own, which registers their kinds and compilers, then calls Run
    // with its command line. Either is refused when its name, an extension or a pattern is
    // taken. Their strings and functions outlive the cook.
    bool RegisterAssetKind(const AssetKindInfo& kind);
    bool RegisterCompiler(const Compiler& compiler);

    template<typename T>
    bool RegisterAssetKind(std::string_view extension)
    {
        return RegisterAssetKind({ T::AssetName, extension, T::AssetVersion });
    }

    int Run(int argc, char** argv);

    // Writes an asset of any registered type, with the error a compiler's writer reports.
    template<typename T>
    SaveResult Save(const std::filesystem::path& path, T& asset, const Links& links, std::string& error, std::span<const u8> bulk = {})
    {
        const SaveResult result = ::SaveAsset(path, asset, links, bulk);

        if (result == SaveResult::Failed)
        {
            error = std::format("failed to write {}", ToUtf8(path));
        }

        return result;
    }

    // The one output of a source that cooks to one asset, at its stem with the kind's extension.
    std::vector<Output> Single(const CompilationTask& task, AssetKind kind);

    const JsonNode& RequireObject(const JsonDocument& document, const JsonNode& node, std::initializer_list<std::string_view> keys = {});
    double RequireNumber(const JsonDocument& document, const JsonNode& node);
    std::vector<double> RequireNumbers(const JsonDocument& document, const JsonNode& node, std::initializer_list<size_t> counts);

    // An object's members once each, in the order they first appear, with the value the
    // last of two equal keys gives.
    std::vector<std::pair<std::string_view, const JsonNode*>> GetMembers(const JsonNode& node);

    struct Dds
    {
        u32 width;
        u32 height;
        u32 mip_count;
        std::vector<u8> data;
    };

    // Compresses the image into BC5 or BC7 blocks with texcomp, with its mips down to 1x1 when
    // asked, so the compiler declares the texcomp tool.
    Dds Compress(CompilationContext& context, const Image& image, BitmapFormat format, bool mips);

    SaveResult WriteImageBitmap(const std::filesystem::path& path, u32 width, u32 height, BitmapFormat format, u32 mip_count, std::span<const u8> texels,
                                BitmapFlags flags, const Links& links, std::string& error);
    ExternalTool FindTool(const std::filesystem::path& directory, std::string_view name);

    // The outputs a cook plans, by cooked path: the kind of each and the source that writes it.
    using PlannedOutputs = std::map<std::string, std::pair<AssetKind, std::string>, std::less<>>;

    struct CookState
    {
        const CookSettings& settings;
        const Target& target;
        const PlannedOutputs& outputs;
        const std::map<std::string, Rules, std::less<>>& rules;
        const Schema* schema;
    };

    // What a compiler reads and writes through, which records what the compilation depended
    // on, the assets it referenced and the files it wrote.
    class CompilationContext
    {
    public:
        CompilationContext(const CookState& state, const Compiler& compiler, const CompilationTask& task, std::span<const Output> outputs,
                           const std::function<std::string(const std::filesystem::path&)>& digest);

        const CompilationTask& task;
        const CookState& state;

        std::map<std::string, std::string> dependencies;
        std::set<std::string> references;
        std::map<std::string, OutputRecord> records;
        std::map<std::string, bool> unchanged;
        std::vector<Diagnostic> diagnostics;
        double tool_duration = 0.0;

        // Reads a file, which is a dependency of the compilation unless it is the source.
        std::vector<u8> Read(const std::filesystem::path& path);

        // Makes a file the compilation reads on its own a dependency, whether it exists or not.
        void Depend(const std::filesystem::path& path);

        void ResolveSettings(std::span<const SettingField> fields) const;

        // Runs an external tool the compiler declares, failing with its diagnostics.
        void Run(std::string_view tool, const std::vector<std::string>& arguments);

        void Warn(std::string code, std::string message, std::optional<SourceLocation> location = {});

        // A folder of its own for the files of the external tools, removed with the context.
        const std::filesystem::path& GetTemporaryDirectory();

        // The asset ID of a planned output of the given kind, which the next written asset
        // depends on, or streams when it is streamed.
        AssetId Reference(std::string_view path, AssetKind kind, std::optional<SourceLocation> location = {}, bool streamed = false);

        // Writes a declared output with the references made since the last one written.
        template<typename Writer>
        void Write(const Output& output, Writer&& writer)
        {
            const Links links = Begin(output);

            std::string error;
            const SaveResult result = writer(state.settings.output / ToPath(output.path), links, error);

            End(output, result, error);
        }

        ~CompilationContext();

    private:
        Links Begin(const Output& output);
        void End(const Output& output, SaveResult result, const std::string& error);

        const Compiler& compiler;
        std::span<const Output> declared;
        const std::function<std::string(const std::filesystem::path&)>& digest;
        std::set<AssetId> pending_dependencies;
        std::set<AssetId> pending_streamed;
        std::filesystem::path temporary;
    };
}
