#include "AssetCompilerUtils.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <mutex>
#include <numeric>
#include <thread>

#include <Hash.h>
#include <Math/Quaternion.h>
#include <Utils/Process.h>
#include <zstd.h>

namespace AssetCompiler
{
    // A package is cooked once and read often, and zstd decompresses as fast at any level,
    // so it takes the ratio of a high one.
    static constexpr int PackageCompressionLevel = 19;

    std::filesystem::path ToPath(std::string_view text)
    {
        return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size()));
    }

    std::string ToUtf8(const std::filesystem::path& path)
    {
        const std::u8string text = path.u8string();

        return std::string(reinterpret_cast<const char*>(text.data()), text.size());
    }

    std::string ToGenericUtf8(const std::filesystem::path& path)
    {
        const std::u8string text = path.generic_u8string();

        return std::string(reinterpret_cast<const char*>(text.data()), text.size());
    }

    SaveResult SavePackage(const std::filesystem::path& directory, const std::filesystem::path& package, std::string& error)
    {
        std::vector<u8> manifest;

        if (!TryLoadFile(directory / "Assets.manifest", manifest))
        {
            error = std::format("failed to read {}/Assets.manifest", ToUtf8(directory));
            return SaveResult::Failed;
        }

        AssetPackageIndex index;
        ArchiveReader reader(manifest);
        reader >> index.registry;

        if (reader.IsError())
        {
            error = std::format("{}/Assets.manifest is not a manifest of this build", ToUtf8(directory));
            return SaveResult::Failed;
        }

        std::vector<u8> blocks;
        std::vector<u8> compressed(ZSTD_compressBound(AssetPackageIndex::BlockSize));

        for (const AssetRecord& record : index.registry.records)
        {
            std::vector<u8> file;

            if (!TryLoadFile(directory / ToPath(record.path), file) || file.size() != record.size)
            {
                error = std::format("{} changed since Assets.manifest was written", record.path);
                return SaveResult::Failed;
            }

            for (u64 offset = 0; offset < file.size(); offset += AssetPackageIndex::BlockSize)
            {
                const u64 size = Math::Min(AssetPackageIndex::BlockSize, file.size() - offset);
                const size_t compressed_size = ZSTD_compress(compressed.data(), compressed.size(), file.data() + offset, size, PackageCompressionLevel);

                if (ZSTD_isError(compressed_size))
                {
                    error = std::format("failed to compress {}: {}", record.path, ZSTD_getErrorName(compressed_size));
                    return SaveResult::Failed;
                }

                // A block that compression does not shrink is stored as it is.
                const std::span<const u8> block = compressed_size < size ? std::span<const u8>(compressed.data(), compressed_size) : std::span<const u8>(file.data() + offset, size);
                blocks.insert(blocks.end(), block.begin(), block.end());
                index.block_sizes.push_back(static_cast<u32>(block.size()));
            }
        }

        std::vector<u8> index_data;
        ArchiveWriter index_writer(index_data);
        index_writer << index;
        index_writer.Finish();

        // The size of the index leads it, so a reader reads the index before the blocks.
        std::vector<u8> data;
        ArchiveWriter writer(data);
        const u64 index_size = index_data.size();
        writer << index_size;
        writer.SerializeBytes(index_data.data(), index_data.size());
        writer.SerializeBytes(blocks.data(), blocks.size());
        writer.Finish();

        const SaveResult result = SaveFileAtomic(package, data);

        if (result == SaveResult::Failed)
        {
            error = std::format("failed to write {}", ToUtf8(package));
        }

        return result;
    }

    static std::vector<AssetKindInfo>& GetAssetKinds()
    {
        static std::vector<AssetKindInfo> kinds =
        {
            { ::Bitmap::AssetName, ".bitmap", ::Bitmap::AssetVersion },
            { ::Font::AssetName, ".font", ::Font::AssetVersion },
            { ::SpriteSheet::AssetName, ".sprites", ::SpriteSheet::AssetVersion },
            { ::Level::AssetName, ".level", ::Level::AssetVersion },
            { ::Script::AssetName, ".script", ::Script::AssetVersion },
            { ::Shader::AssetName, ".shader", ::Shader::AssetVersion },
            { ::AudioClip::AssetName, ".audio", ::AudioClip::AssetVersion }
        };

        return kinds;
    }

    bool RegisterAssetKind(const AssetKindInfo& kind)
    {
        std::vector<AssetKindInfo>& kinds = GetAssetKinds();
        const bool taken = std::ranges::any_of(kinds, [&](const AssetKindInfo& other)
        {
            return other.name == kind.name || other.extension == kind.extension;
        });

        if (taken || kind.extension.empty() || kind.extension.front() != '.')
        {
            return false;
        }

        kinds.push_back(kind);
        return true;
    }

    const AssetKindInfo& GetAssetKindInfo(AssetKind kind)
    {
        const std::vector<AssetKindInfo>& kinds = GetAssetKinds();
        const auto found = std::ranges::find(kinds, kind, &AssetKindInfo::name);

        if (found == kinds.end())
        {
            throw Fail("CK9001", std::format("no kind of asset is named {}", kind));
        }

        return *found;
    }

    const AssetKindInfo* FindAssetKind(std::string_view path)
    {
        const std::string_view name = path.substr(path.rfind('/') + 1);
        const size_t dot = name.rfind('.');

        if (dot == std::string_view::npos || dot == 0)
        {
            return nullptr;
        }

        const std::vector<AssetKindInfo>& kinds = GetAssetKinds();
        const auto found = std::ranges::find(kinds, name.substr(dot), &AssetKindInfo::extension);

        return found != kinds.end() ? &*found : nullptr;
    }

    std::string Digest(std::span<const u8> data)
    {
        return std::format("{:016x}", HashBytes(data));
    }

    std::vector<u8> ReadSource(const std::filesystem::path& path)
    {
        std::vector<u8> data;

        if (!TryLoadFile(path, data))
        {
            throw Fail("CK2001", "the file cannot be read", SourceLocation{ path });
        }

        return data;
    }

    std::string QuoteJson(std::string_view text)
    {
        std::string quoted = "\"";

        for (const char character : text)
        {
            switch (character)
            {
            case '"': quoted += "\\\""; break;
            case '\\': quoted += "\\\\"; break;
            case '\n': quoted += "\\n"; break;
            case '\r': quoted += "\\r"; break;
            case '\t': quoted += "\\t"; break;
            default:
                quoted += static_cast<u8>(character) < 0x20 ? std::format("\\u{:04x}", static_cast<u8>(character)) : std::string(1, character);
            }
        }

        return quoted + "\"";
    }

    std::vector<std::pair<std::string_view, const JsonNode*>> GetMembers(const JsonNode& node)
    {
        std::vector<std::pair<std::string_view, const JsonNode*>> members;

        for (size_t index = 0; index < node.keys.size(); ++index)
        {
            const auto found = std::ranges::find(members, std::string_view(node.keys[index]), &std::pair<std::string_view, const JsonNode*>::first);

            if (found != members.end())
            {
                found->second = &node.items[index];
            }
            else
            {
                members.emplace_back(node.keys[index], &node.items[index]);
            }
        }

        return members;
    }

    ExternalTool FindTool(const std::filesystem::path& directory, std::string_view name)
    {
        static std::mutex mutex;
        static std::map<std::filesystem::path, ExternalTool> tools;

#if RK_PLATFORM_WINDOWS
        const std::filesystem::path executable = directory / ToPath(std::string(name) + ".exe");
#elif RK_PLATFORM_LINUX
        const std::filesystem::path executable = directory / ToPath(name);
#endif
        const std::lock_guard lock(mutex);

        if (const auto found = tools.find(executable); found != tools.end())
        {
            return found->second;
        }

        // slangc loads the compiler from libraries beside it, which change its output as
        // much as the program does.
        const bool slang = name == "slangc";
        std::vector<std::filesystem::path> files = { executable };
        std::vector<u8> data;

        if (slang)
        {
#if RK_PLATFORM_WINDOWS
            const std::filesystem::path lib_dir = directory;
            const auto is_slang_lib = [](std::string_view file)
            {
                return file.starts_with("slang-") && file.ends_with(".dll");
            };
#elif RK_PLATFORM_LINUX
            const std::filesystem::path lib_dir = directory.parent_path() / "lib";
            const auto is_slang_lib = [](std::string_view file)
            {
                return file.starts_with("libslang") && file.find(".so") != std::string_view::npos;
            };
#endif
            std::vector<std::filesystem::path> libraries;
            std::error_code error;

            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(lib_dir, error))
            {
                std::error_code entry_error;
                const std::string filename = ToUtf8(entry.path().filename());

                if (!entry.is_symlink(entry_error) && entry.is_regular_file(entry_error) && is_slang_lib(filename))
                {
                    libraries.push_back(entry.path());
                }
            }

            std::ranges::sort(libraries);

            if (libraries.empty())
            {
                throw Fail("CK3002", std::format("the external tool {} is missing its libraries in {}", name, ToUtf8(lib_dir)));
            }

            files.insert(files.end(), libraries.begin(), libraries.end());
        }

        for (const std::filesystem::path& file : files)
        {
            std::vector<u8> bytes;

            if (!TryLoadFile(file, bytes))
            {
                throw Fail("CK3002", std::format("the external tool {} is missing, expected at {}", name, ToUtf8(file)));
            }

            data.insert(data.end(), bytes.begin(), bytes.end());
        }

        return tools[executable] = { std::string(name), executable, Digest(data), slang };
    }

    // A diagnostic of slangc with -enable-machine-readable-diagnostics: its code, severity,
    // file, line, column, end line, end column and message, apart by tabs.
    static std::optional<Diagnostic> ParseSlangDiagnostic(std::string_view line)
    {
        std::vector<std::string_view> fields;

        for (size_t start = 0; fields.size() < 7;)
        {
            const size_t tab = line.find('\t', start);

            if (tab == std::string_view::npos)
            {
                return std::nullopt;
            }

            fields.push_back(line.substr(start, tab - start));
            start = tab + 1;

            if (fields.size() == 7)
            {
                fields.push_back(line.substr(start));
            }
        }

        const auto digit = [](char character)
        {
            return character >= '0' && character <= '9';
        };

        const auto number = [&](std::string_view text)
        {
            return !text.empty() && std::ranges::all_of(text, digit);
        };

        if (fields[0].empty() || (fields[1] != "error" && fields[1] != "warning") || fields[2].empty() || !number(fields[3]) || !number(fields[4]) || !number(fields[5]) || !number(fields[6]))
        {
            return std::nullopt;
        }

        const SourceLocation location{ ToPath(fields[2]), static_cast<u32>(std::stoul(std::string(fields[3]))), static_cast<u32>(std::stoul(std::string(fields[4]))) };

        return Diagnostic{ fields[1] == "warning" ? Severity::Warning : Severity::Error, "CK3001", std::string(fields[7]), location };
    }

    // Runs the tool and returns how long it took, or fails with what it reported.
    static double RunTool(const ExternalTool& tool, const std::vector<std::string>& arguments)
    {
        const auto started = std::chrono::steady_clock::now();
        Process process({ tool.executable, arguments, {} });
        std::string output;

        while (process.IsRunning())
        {
            process.ReadOutput(output);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }

        process.ReadOutput(output);

        const int code = process.GetExitCode();

        if (code == 0)
        {
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        }

        std::vector<std::string_view> lines;
        std::vector<Diagnostic> diagnostics;

        for (size_t start = 0; start < output.size();)
        {
            const size_t end = Math::Min(output.find('\n', start), output.size());
            std::string_view line = std::string_view(output).substr(start, end - start);
            start = end + 1;

            if (line.ends_with('\r'))
            {
                line.remove_suffix(1);
            }

            if (line.find_first_not_of(" \t") == std::string_view::npos)
            {
                continue;
            }

            lines.push_back(line);

            if (std::optional<Diagnostic> diagnostic = tool.slang_diagnostics ? ParseSlangDiagnostic(line) : std::nullopt)
            {
                diagnostics.push_back(std::move(*diagnostic));
            }
        }

        if (!diagnostics.empty())
        {
            throw CompilationError(std::move(diagnostics));
        }

        std::string tail;

        for (size_t index = lines.size() > 20 ? lines.size() - 20 : 0; index < lines.size(); ++index)
        {
            tail += std::format("\n{}", lines[index]);
        }

        throw Fail("CK3001", std::format("{} exited with code {}{}", tool.name, code, tail));
    }

    CompilationContext::CompilationContext(const CookState& state, const Compiler& compiler, const CompilationTask& task, std::span<const Output> outputs,
                                           const std::function<std::string(const std::filesystem::path&)>& digest)
        : task(task)
        , state(state)
        , compiler(compiler)
        , declared(outputs)
        , digest(digest)
    {
    }

    CompilationContext::~CompilationContext()
    {
        std::error_code error;

        if (!temporary.empty())
        {
            std::filesystem::remove_all(temporary, error);
        }
    }

    std::vector<u8> CompilationContext::Read(const std::filesystem::path& path)
    {
        std::vector<u8> data = ReadSource(path);

        if (path != task.source)
        {
            dependencies[ToUtf8(path)] = Digest(data);
        }

        return data;
    }

    void CompilationContext::Depend(const std::filesystem::path& path)
    {
        dependencies[ToUtf8(path)] = digest(path);
    }

    void CompilationContext::ResolveSettings(std::span<const SettingField> fields) const
    {
        AssetCompiler::ResolveSettings(state.rules.find(task.mount)->second, task.relative, compiler.section, fields);
    }

    void CompilationContext::Run(std::string_view tool, const std::vector<std::string>& arguments)
    {
        if (std::ranges::find(compiler.tools, tool) == compiler.tools.end())
        {
            throw Fail("CK9001", std::format("{} does not declare the tool {}", compiler.name, tool));
        }

        tool_duration += RunTool(FindTool(state.settings.tools, tool), arguments);
    }

    void CompilationContext::Warn(std::string code, std::string message, std::optional<SourceLocation> location)
    {
        diagnostics.push_back({ Severity::Warning, std::move(code), std::move(message), std::move(location) });
    }

    const std::filesystem::path& CompilationContext::GetTemporaryDirectory()
    {
        static std::atomic<u64> counter = 0;

        if (temporary.empty())
        {
            const u64 now = static_cast<u64>(std::chrono::system_clock::now().time_since_epoch().count());
            temporary = std::filesystem::temp_directory_path() / "RocketAssetCompiler" / std::format("{:x}-{:x}", now, counter++);
            std::filesystem::create_directories(temporary);
        }

        return temporary;
    }

    AssetId CompilationContext::Reference(std::string_view path, AssetKind kind, std::optional<SourceLocation> location, bool streamed)
    {
        const auto entry = state.outputs.find(path);
        const SourceLocation where = location.value_or(SourceLocation{ task.source });

        if (entry == state.outputs.end())
        {
            throw Fail("CK1001", std::format("{} is not compiled from any source", path), where);
        }

        if (entry->second.first != kind)
        {
            throw Fail("CK1002", std::format("{} is a {}, not a {}", path, GetAssetKindInfo(entry->second.first).name, GetAssetKindInfo(kind).name), where);
        }

        const AssetId id = HashName(path);
        (streamed ? pending_streamed : pending_dependencies).insert(id);
        references.emplace(path);

        return id;
    }

    Links CompilationContext::Begin(const Output& output)
    {
        if (std::ranges::find(declared, output) == declared.end())
        {
            throw Fail("CK9001", std::format("{} is not an output the compiler declared", output.path), SourceLocation{ task.source });
        }

        if (records.contains(output.path))
        {
            throw Fail("CK9001", std::format("{} was written twice", output.path), SourceLocation{ task.source });
        }

        Links links{ { pending_dependencies.begin(), pending_dependencies.end() }, { pending_streamed.begin(), pending_streamed.end() } };
        pending_dependencies.clear();
        pending_streamed.clear();

        return links;
    }

    void CompilationContext::End(const Output& output, SaveResult result, const std::string& error)
    {
        if (result == SaveResult::Failed)
        {
            throw Fail("CK4001", std::format("{}: {}", output.path, error), SourceLocation{ task.source });
        }

        const std::vector<u8> data = ReadSource(state.settings.output / ToPath(output.path));

        records[output.path] = { output.path, data.size(), Digest(data) };
        unchanged[output.path] = result == SaveResult::Unchanged;
    }

    // Compilers

    std::vector<Output> Single(const CompilationTask& task, AssetKind kind)
    {
        return { { task.stem + std::string(GetAssetKindInfo(kind).extension), kind } };
    }

    const JsonNode& RequireObject(const JsonDocument& document, const JsonNode& node, std::initializer_list<std::string_view> keys)
    {
        if (node.type != JsonNode::Type::Object)
        {
            throw document.Fail("CK2012", "expected an object", node);
        }

        for (size_t index = 0; index < node.keys.size() && keys.size() > 0; ++index)
        {
            if (std::ranges::find(keys, node.keys[index]) == keys.end())
            {
                throw document.Fail("CK2010", std::format("unknown field '{}'", node.keys[index]), node.items[index]);
            }
        }

        return node;
    }

    double RequireNumber(const JsonDocument& document, const JsonNode& node)
    {
        if (!node.IsNumber())
        {
            throw document.Fail("CK2012", "expected a number", node);
        }

        return node.AsNumber();
    }

    std::vector<double> RequireNumbers(const JsonDocument& document, const JsonNode& node, std::initializer_list<size_t> counts)
    {
        if (node.type != JsonNode::Type::Array || std::ranges::find(counts, node.items.size()) == counts.end())
        {
            std::string expected;

            for (const size_t count : counts)
            {
                expected += (expected.empty() ? "" : " or ") + std::to_string(count);
            }

            throw document.Fail("CK2012", std::format("expected an array of {} numbers", expected), node);
        }

        std::vector<double> numbers;
        std::ranges::transform(node.items, std::back_inserter(numbers), [&](const JsonNode& item)
        {
            return RequireNumber(document, item);
        });

        return numbers;
    }

    static bool IsUtf8(std::span<const u8> data)
    {
        for (size_t index = 0; index < data.size();)
        {
            const u8 lead = data[index];
            const size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 0;

            if (length == 0 || index + length > data.size())
            {
                return false;
            }

            for (size_t next = 1; next < length; ++next)
            {
                if ((data[index + next] & 0xC0) != 0x80)
                {
                    return false;
                }
            }

            index += length;
        }

        return true;
    }

    static void CompileScript(const CompilationTask& task, CompilationContext& context)
    {
        std::vector<u8> data = context.Read(task.source);
        std::span<const u8> text = data;

        if (text.size() >= 3 && text[0] == 0xEF && text[1] == 0xBB && text[2] == 0xBF)
        {
            text = text.subspan(3);
        }

        if (!IsUtf8(text))
        {
            throw Fail("CK2001", "the script is not valid UTF-8", SourceLocation{ task.source });
        }

        Script script{ task.GetName(), std::string(text.begin(), text.end()) };

        context.Write(Single(task, ::Script::AssetName)[0], [&](const auto& path, const Links& links, std::string& error)
        {
            return WriteScript(path, script, links, error);
        });
    }

    Dds Compress(CompilationContext& context, const Image& image, BitmapFormat format, bool mips)
    {
        constexpr size_t DdsData = 4 + 124 + 20;
        const std::filesystem::path& directory = context.GetTemporaryDirectory();
        std::vector<u8> tga(18 + image.pixels.size());

        tga[2] = 2;
        tga[12] = static_cast<u8>(image.width);
        tga[13] = static_cast<u8>(image.width >> 8);
        tga[14] = static_cast<u8>(image.height);
        tga[15] = static_cast<u8>(image.height >> 8);
        tga[16] = 32;

        // Eight bits of alpha, and the rows top first.
        tga[17] = 0x28;

        for (size_t pixel = 0; pixel < image.pixels.size(); pixel += 4)
        {
            const u8 bgra[] = { image.pixels[pixel + 2], image.pixels[pixel + 1], image.pixels[pixel], image.pixels[pixel + 3] };
            std::memcpy(tga.data() + 18 + pixel, bgra, 4);
        }

        if (SaveFileAtomic(directory / "image.tga", tga) == SaveResult::Failed)
        {
            throw Fail("CK3001", "the image for texconv cannot be written");
        }

        context.Run("texconv", { "-nologo", "-y", "-dx10", "-m", mips ? "0" : "1", "-if", "BOX", "-f", format == BitmapFormat::BC5 ? "BC5_UNORM" : "BC7_UNORM",
                                 "-o", ToUtf8(directory), ToUtf8(directory / "image.tga") });

        std::vector<u8> data = ReadSource(directory / "image.dds");

        if (data.size() <= DdsData || std::memcmp(data.data(), "DDS ", 4) != 0 || std::memcmp(data.data() + 84, "DX10", 4) != 0)
        {
            throw Fail("CK3001", "texconv wrote a file that is not a DX10 DDS");
        }

        const auto read = [&](size_t offset)
        {
            u32 value;
            std::memcpy(&value, data.data() + offset, 4);
            return value;
        };

        return { read(16), read(12), read(28), std::vector<u8>(data.begin() + DdsData, data.end()) };
    }

    SaveResult WriteImageBitmap(const std::filesystem::path& path, u32 width, u32 height, BitmapFormat format, u32 mip_count, std::span<const u8> texels, BitmapFlags flags, const Links& links, std::string& error)
    {
        Bitmap bitmap;
        bitmap.width = width;
        bitmap.height = height;
        bitmap.format = format;
        bitmap.mip_count = mip_count;
        bitmap.flags = flags;

        return WriteBitmap(path, bitmap, texels, links, error);
    }

    static void CompileTexture(const CompilationTask& task, CompilationContext& context)
    {
        std::string compression = "bc7";
        bool mips = true;
        bool bleed = true;
        bool cpu_readable = false;
        const SettingField fields[] = { { "compression", &compression }, { "mips", &mips }, { "bleed", &bleed }, { "cpu_readable", &cpu_readable } };
        const SourceLocation location{ task.source };

        context.ResolveSettings(fields);

        if (compression != "none" && compression != "bc5" && compression != "bc7")
        {
            throw Fail("CK2003", std::format("unknown texture compression '{}'", compression), location);
        }

        if (compression == "none" && (mips || bleed))
        {
            throw Fail("CK2003", "an uncompressed texture has no mips and no bleed", location);
        }

        Image image = DecodeImage(context.Read(task.source));
        const Output output = Single(task, ::Bitmap::AssetName)[0];
        const BitmapFlags flags = cpu_readable ? BitmapFlags::CpuReadable : BitmapFlags::None;

        if (compression == "none")
        {
            context.Write(output, [&](const auto& path, const Links& links, std::string& error)
            {
                return WriteImageBitmap(path, image.width, image.height, BitmapFormat::RGBA8, 1, image.pixels, flags, links, error);
            });
            return;
        }

        const BitmapFormat format = compression == "bc5" ? BitmapFormat::BC5 : BitmapFormat::BC7;

        if (bleed)
        {
            BleedImage(image);
        }

        const Dds dds = Compress(context, image, format, mips);

        context.Write(output, [&](const auto& path, const Links& links, std::string& error)
        {
            return WriteImageBitmap(path, dds.width, dds.height, format, dds.mip_count, dds.data, flags, links, error);
        });
    }

    static std::vector<Output> FontOutputs(const CompilationTask& task)
    {
        return { Single(task, ::Font::AssetName)[0], Single(task, ::Bitmap::AssetName)[0] };
    }

    static void CompileFont(const CompilationTask& task, CompilationContext& context)
    {
        const std::vector<Output> outputs = FontOutputs(task);
        const std::filesystem::path& directory = context.GetTemporaryDirectory();

        context.Run("msdf-atlas-gen", { "-font", ToUtf8(task.source), "-type", "msdf", "-format", "png", "-size", "32", "-pxrange", "2",
                                        "-imageout", ToUtf8(directory / "atlas.png"), "-json", ToUtf8(directory / "atlas.json") });

        const Image image = DecodeImage(ReadSource(directory / "atlas.png"));
        Font font;
        std::memset(&font, 0, sizeof(font));

        try
        {
            const JsonDocument layout = ParseJson(ReadSource(directory / "atlas.json"), directory / "atlas.json");
            const auto number = [&](const JsonNode& node, std::string_view key)
            {
                const JsonNode* found = node.Find(key);

                if (found == nullptr || !found->IsNumber())
                {
                    throw Fail("CK3001", std::format("'{}' is missing", key));
                }

                return static_cast<float>(found->AsNumber());
            };
            const auto bounds = [&](const JsonNode& glyph, std::string_view key, float* values)
            {
                if (const JsonNode* box = glyph.Find(key); box != nullptr && !box->keys.empty())
                {
                    values[0] = number(*box, "left");
                    values[1] = number(*box, "bottom");
                    values[2] = number(*box, "right");
                    values[3] = number(*box, "top");
                }
            };

            const JsonNode& atlas = GetMember(layout.root, "atlas", layout.path);
            const JsonNode& metrics = GetMember(layout.root, "metrics", layout.path);
            font.data = { number(atlas, "width"), number(atlas, "height"), number(atlas, "size"), number(atlas, "distanceRange"), number(metrics, "lineHeight"),
                          number(metrics, "ascender"), number(metrics, "descender"), number(metrics, "underlineY"), number(metrics, "underlineThickness") };

            for (u32 index = 0; index < FontGlyphCount; ++index)
            {
                font.glyphs[index].unicode = FontFirstGlyph + index;
            }

            for (const JsonNode& glyph : GetMember(layout.root, "glyphs", layout.path).items)
            {
                const i64 code = GetInteger(glyph, "unicode", layout.path);

                if (code < FontFirstGlyph || code >= FontFirstGlyph + FontGlyphCount)
                {
                    continue;
                }

                FontGlyph& target = font.glyphs[code - FontFirstGlyph];
                target.advance = glyph.Find("advance") != nullptr ? number(glyph, "advance") : 0.0f;
                bounds(glyph, "planeBounds", &target.plane_bounds_left);
                bounds(glyph, "atlasBounds", &target.atlas_bounds_left);
            }
        }
        catch (const CompilationError& error)
        {
            throw Fail("CK3001", std::format("msdf-atlas-gen wrote a layout that cannot be read: {}", error.diagnostics[0].message));
        }

        context.Write(outputs[1], [&](const auto& path, const Links& links, std::string& error)
        {
            return WriteImageBitmap(path, image.width, image.height, BitmapFormat::RGBA8, 1, image.pixels, BitmapFlags::None, links, error);
        });

        font.atlas = context.Reference(outputs[1].path, ::Bitmap::AssetName);

        context.Write(outputs[0], [&](const auto& path, const Links& links, std::string& error)
        {
            return WriteFont(path, font, links, error);
        });
    }

    static std::vector<Output> SpriteSheetOutputs(const CompilationTask& task)
    {
        return Single(task, ::SpriteSheet::AssetName);
    }

    // The atlas, by the cooked path of its bitmap as a material names its maps, and the rectangle
    // of each sprite in pixels from the atlas's top left:
    // { "atlas": "Game/UI/Icons.bitmap", "sprites": { "close": { "x": 0, "y": 0, "width": 32, "height": 32 } } }
    static void CompileSpriteSheet(const CompilationTask& task, CompilationContext& context)
    {
        const JsonDocument document = ParseJson(context.Read(task.source), task.source);
        const JsonNode& root = RequireObject(document, document.root, { "atlas", "sprites" });
        const JsonNode& atlas = GetMember(root, "atlas", document.path);
        const JsonNode& sprites = RequireObject(document, GetMember(root, "sprites", document.path));

        if (atlas.type != JsonNode::Type::String)
        {
            throw document.Fail("CK2012", "expected the path of a bitmap", atlas);
        }

        const auto pixels = [&](const JsonNode& rect, std::string_view key)
        {
            const JsonNode& node = GetMember(rect, key, document.path);

            if (node.type != JsonNode::Type::Integer || node.integer < 0 || node.integer > (std::numeric_limits<u32>::max)())
            {
                throw document.Fail("CK2012", "expected a whole number of pixels", node);
            }

            return static_cast<u32>(node.integer);
        };

        SpriteSheet sheet;
        sheet.atlas = context.Reference(atlas.string, ::Bitmap::AssetName, document.Locate(atlas));

        for (const auto& [name, node] : GetMembers(sprites))
        {
            const JsonNode& rect = RequireObject(document, *node, { "x", "y", "width", "height" });
            const SpriteRect& sprite = sheet.sprites.emplace_back(SpriteRect{ std::string(name), pixels(rect, "x"), pixels(rect, "y"), pixels(rect, "width"), pixels(rect, "height") });

            if (sprite.width == 0 || sprite.height == 0)
            {
                throw document.Fail("CK2012", std::format("the sprite '{}' is empty", name), rect);
            }
        }

        std::ranges::sort(sheet.sprites, std::less<>(), &SpriteRect::name);

        context.Write(SpriteSheetOutputs(task)[0], [&](const auto& path, const Links& links, std::string& error)
        {
            return WriteSpriteSheet(path, sheet, links, error);
        });
    }

    static void CompileAudio(const CompilationTask& task, CompilationContext& context)
    {
        std::string compression = "qoa";
        const SettingField fields[] = { { "compression", &compression } };
        const SourceLocation location{ task.source };

        context.ResolveSettings(fields);

        if (compression != "none" && compression != "qoa")
        {
            throw Fail("CK2003", std::format("unknown audio compression '{}'", compression), location);
        }

        Wav wav = ReadWav(context.Read(task.source));

        if (wav.channel_count > 2)
        {
            throw Fail("CK2001", std::format("a sound has one or two channels, not {}", wav.channel_count), location);
        }

        const AudioClipDesc clip{ wav.sample_rate, wav.channel_count, compression == "qoa" ? AudioCompression::Qoa : AudioCompression::None, std::move(wav.samples) };

        context.Write(Single(task, ::AudioClip::AssetName)[0], [&](const auto& path, const Links& links, std::string& error)
        {
            return WriteAudioClip(path, clip, links, error);
        });
    }

    struct FieldType
    {
        std::string_view name;
        u32 size;
        u32 count;
        bool is_float;
        bool is_signed;
    };

    static constexpr FieldType FieldTypes[] =
    {
        { "bool", 1, 1, false, false },
        { "float", 4, 1, true, true },
        { "double", 8, 1, true, true },
        { "int8_t", 1, 1, false, true },
        { "int16_t", 2, 1, false, true },
        { "int32_t", 4, 1, false, true },
        { "int64_t", 8, 1, false, true },
        { "uint8_t", 1, 1, false, false },
        { "uint16_t", 2, 1, false, false },
        { "uint32_t", 4, 1, false, false },
        { "uint64_t", 8, 1, false, false },
        { "Vector2", 4, 2, true, true },
        { "Vector3", 4, 3, true, true },
        { "Vector4", 4, 4, true, true },
        { "LinearColor", 4, 4, true, true },
        { "Quaternion", 4, 4, true, true }
    };

    static void AppendBytes(std::vector<u8>& bytes, const void* value, size_t size)
    {
        const u8* data = static_cast<const u8*>(value);
        bytes.insert(bytes.end(), data, data + size);
    }

    // The bytes of one value of a field of a component, as the game lays the field out.
    static std::vector<u8> EncodeValue(const JsonDocument& document, const JsonNode& node, const FieldSchema& field, CompilationContext& context)
    {
        const auto type = std::ranges::find(FieldTypes, field.type, &FieldType::name);

        if (type == std::end(FieldTypes))
        {
            throw document.Fail("CK9001", std::format("the field {} has the type {}, which levels cannot hold", field.name, field.type), node);
        }

        std::vector<u8> bytes;

        if (type->name == "bool")
        {
            if (node.type != JsonNode::Type::Boolean)
            {
                throw document.Fail("CK2012", "expected true or false", node);
            }

            bytes.push_back(node.boolean ? 1 : 0);
            return bytes;
        }

        if (!type->is_float)
        {
            u64 value = 0;

            if (node.type == JsonNode::Type::String && !field.enumerators.empty())
            {
                const auto found = std::ranges::find(field.enumerators, node.string);

                if (found == field.enumerators.end())
                {
                    std::string names;

                    for (const std::string& enumerator : field.enumerators)
                    {
                        names += (names.empty() ? "" : ", ") + enumerator;
                    }

                    throw document.Fail("CK2012", std::format("'{}' is not one of {}", node.string, names), node);
                }

                value = static_cast<u64>(found - field.enumerators.begin());
            }
            else if (node.type == JsonNode::Type::String && type->name == "uint64_t")
            {
                const AssetKindInfo* kind = FindAssetKind(node.string);

                if (kind == nullptr)
                {
                    throw document.Fail("CK1002", std::format("{} is not the path of a compiled asset", node.string), node);
                }

                value = context.Reference(node.string, kind->name, document.Locate(node));
            }
            else
            {
                const u32 bits = type->size * 8;
                const i64 minimum = type->is_signed ? (bits == 64 ? (std::numeric_limits<i64>::min)() : -(i64(1) << (bits - 1))) : 0;
                const u64 maximum = type->is_signed ? (u64(1) << (bits - 1)) - 1 : (bits == 64 ? (std::numeric_limits<u64>::max)() : (u64(1) << bits) - 1);

                if (node.type != JsonNode::Type::Integer || node.integer < minimum || (node.integer > 0 && static_cast<u64>(node.integer) > maximum))
                {
                    throw document.Fail("CK2012", std::format("expected an integer from {} to {}", minimum, maximum), node);
                }

                value = static_cast<u64>(node.integer);
            }

            AppendBytes(bytes, &value, type->size);
            return bytes;
        }

        std::vector<double> values;

        if (type->name == "Quaternion")
        {
            values = RequireNumbers(document, node, { 3, 4 });

            if (values.size() == 3)
            {
                const Math::Quaternion<double> rotation = Math::Quaternion<double>::FromEulerAngles(Vector3d(values[0], values[1], values[2]));
                values.assign(std::begin(rotation.Data), std::end(rotation.Data));
            }
        }
        else
        {
            values = type->count == 1 ? std::vector<double>{ RequireNumber(document, node) } : RequireNumbers(document, node, { type->count });
        }

        for (const double value : values)
        {
            const float narrow = static_cast<float>(value);

            if (type->size == 4 ? !std::isfinite(narrow) : !std::isfinite(value))
            {
                throw document.Fail("CK2012", std::format("a value does not fit {}", field.type), node);
            }

            type->size == 4 ? AppendBytes(bytes, &narrow, sizeof(narrow)) : AppendBytes(bytes, &value, sizeof(value));
        }

        return bytes;
    }

    // An array takes up to its count of elements, and those left out keep their defaults.
    static std::vector<u8> EncodeField(const JsonDocument& document, const JsonNode& node, const FieldSchema& field, CompilationContext& context)
    {
        if (field.count == 0)
        {
            return EncodeValue(document, node, field, context);
        }

        if (node.type != JsonNode::Type::Array || node.items.empty() || node.items.size() > field.count)
        {
            throw document.Fail("CK2012", std::format("expected an array of 1 to {} values", field.count), node);
        }

        std::vector<u8> bytes;

        for (const JsonNode& item : node.items)
        {
            const std::vector<u8> element = EncodeValue(document, item, field, context);
            bytes.insert(bytes.end(), element.begin(), element.end());
        }

        return bytes;
    }

    static void CompileLevel(const CompilationTask& task, CompilationContext& context)
    {
        const Schema* schema = context.state.schema;

        if (schema == nullptr)
        {
            throw Fail("CK2003", "levels are compiled against a --schema", SourceLocation{ task.source });
        }

        context.Depend(context.state.settings.schema);

        const JsonDocument document = ParseJson(context.Read(task.source), task.source);
        const JsonNode* actors = RequireObject(document, document.root, { "version", "actors" }).Find("actors");

        if (actors == nullptr || actors->type != JsonNode::Type::Array || actors->items.size() > schema->max_actors)
        {
            throw document.Fail("CK2012", std::format("a level holds an array of at most {} actors", schema->max_actors), actors != nullptr ? *actors : document.root);
        }

        std::vector<std::vector<ActorID>> holders(schema->components.size());
        std::vector<std::vector<u8>> rows(schema->components.size());

        for (size_t actor = 0; actor < actors->items.size(); ++actor)
        {
            for (const auto& [key, node] : GetMembers(RequireObject(document, actors->items[actor])))
            {
                const auto component = std::ranges::find(schema->components, key, &ComponentSchema::name);
                const size_t index = static_cast<size_t>(component - schema->components.begin());

                if (key == "id")
                {
                    continue;
                }

                if (component == schema->components.end())
                {
                    context.Warn("CK2011", std::format("unknown component '{}', which is ignored", key), document.Locate(*node));
                    continue;
                }

                if (holders[index].size() == component->capacity)
                {
                    throw document.Fail("CK2012", std::format("more than the {} actors the game holds of '{}'", component->capacity, key), *node);
                }

                std::vector<u8> data = component->initial;
                data.resize(Math::Max(data.size(), static_cast<size_t>(component->stride)));

                for (const auto& [field_name, value] : GetMembers(RequireObject(document, *node)))
                {
                    const auto field = std::ranges::find(component->fields, field_name, &FieldSchema::name);

                    if (field == component->fields.end())
                    {
                        throw document.Fail("CK2010", std::format("'{}' is not a field of '{}'", field_name, component->name), *value);
                    }

                    const std::vector<u8> encoded = EncodeField(document, *value, *field, context);

                    if (field->offset + encoded.size() > component->stride)
                    {
                        throw document.Fail("CK9001", std::format("the field {} does not fit the {} bytes of {}", field->name, component->stride, component->name), *value);
                    }

                    std::ranges::copy(encoded, data.begin() + field->offset);
                }

                holders[index].push_back(static_cast<ActorID>(actor));
                rows[index].insert(rows[index].end(), data.begin(), data.begin() + component->stride);
            }
        }

        std::vector<ECS::ImageComponent> components;

        for (size_t index = 0; index < schema->components.size(); ++index)
        {
            components.push_back({ schema->components[index].hash, schema->components[index].stride, holders[index], std::as_bytes(std::span(rows[index])) });
        }

        const u32 actor_count = static_cast<u32>(actors->items.size());

        context.Write(Single(task, ::Level::AssetName)[0], [&](const auto& path, const Links& links, std::string& error)
        {
            return WriteLevel(path, schema->max_actors, actor_count, components, links, error);
        });
    }

    struct ShaderStageInfo
    {
        std::string_view suffix;
        std::string_view name;
        ShaderStage stage;
        std::string_view slang_stage;
        std::string_view entry;
    };

    static constexpr ShaderStageInfo ShaderStages[] =
    {
        { ".vert.hlsl", "vert", ShaderStage::Vertex, "vertex", "VSMain" },
        { ".frag.hlsl", "frag", ShaderStage::Fragment, "fragment", "PSMain" },
        { ".comp.hlsl", "comp", ShaderStage::Compute, "compute", "CSMain" }
    };

    static bool EndsWithLowered(std::string_view text, std::string_view suffix)
    {
        return text.size() >= suffix.size() && std::ranges::equal(text.substr(text.size() - suffix.size()), suffix, [](char a, char b)
        {
            return std::tolower(static_cast<u8>(a)) == b;
        });
    }

    static const ShaderStageInfo& GetShaderStage(const CompilationTask& task)
    {
        return *std::ranges::find_if(ShaderStages, [&](const ShaderStageInfo& stage)
        {
            return EndsWithLowered(task.relative, stage.suffix);
        });
    }

    static std::vector<Output> ShaderOutputs(const CompilationTask& task)
    {
        return { { std::format("{}.{}{}", task.stem, GetShaderStage(task).name, GetAssetKindInfo(::Shader::AssetName).extension), ::Shader::AssetName } };
    }

    // The files the text includes, found next to the file that includes them or in the
    // include folders, and the ones they include in turn, each a dependency.
    static void ScanIncludes(CompilationContext& context, const std::filesystem::path& path, std::span<const u8> text, std::span<const std::filesystem::path> directories, std::set<std::filesystem::path>& seen)
    {
        const std::string_view source(reinterpret_cast<const char*>(text.data()), text.size());

        for (size_t start = 0; start < source.size();)
        {
            const size_t end = Math::Min(source.find('\n', start), source.size());
            std::string_view line = source.substr(start, end - start);
            start = end + 1;

            const auto skip = [&]
            {
                line.remove_prefix(Math::Min(line.find_first_not_of(" \t\r\f\v"), line.size()));
            };

            skip();

            if (!line.starts_with('#'))
            {
                continue;
            }

            line.remove_prefix(1);
            skip();

            if (!line.starts_with("include") || line.size() < 8 || line.find_first_of(" \t") != 7)
            {
                continue;
            }

            line.remove_prefix(7);
            skip();

            const char close = line.starts_with('"') ? '"' : line.starts_with('<') ? '>' : '\0';
            const size_t closing = close != '\0' ? line.find(close, 1) : std::string_view::npos;

            if (closing == std::string_view::npos || closing == 1)
            {
                continue;
            }

            const std::filesystem::path name = ToPath(line.substr(1, closing - 1));
            std::error_code error;

            for (const std::filesystem::path& directory : [&] { std::vector<std::filesystem::path> all = { path.parent_path() }; all.insert(all.end(), directories.begin(), directories.end()); return all; }())
            {
                if (!std::filesystem::is_regular_file(directory / name, error))
                {
                    continue;
                }

                const std::filesystem::path included = std::filesystem::weakly_canonical(directory / name, error);

                if (seen.insert(included).second)
                {
                    context.Depend(included);

                    std::vector<u8> data;
                    TryLoadFile(included, data);
                    ScanIncludes(context, included, data, directories, seen);
                }

                break;
            }
        }
    }

    static void CompileShader(const CompilationTask& task, CompilationContext& context)
    {
        const Target& target = context.state.target;

        if (target.shader_format != "spirv")
        {
            throw Fail("CK2003", std::format("the target {} needs {} shaders, and only spirv is compiled", target.name, target.shader_format), SourceLocation{ task.source });
        }

        std::vector<std::string> include_dirs = { "Shaders" };
        const SettingField fields[] = { { "include_dirs", &include_dirs } };
        context.ResolveSettings(fields);

        const ShaderStageInfo& stage = GetShaderStage(task);
        const std::filesystem::path root = context.state.settings.mounts.empty() ? std::filesystem::path() :
            std::ranges::find(context.state.settings.mounts, task.mount, &Mount::name)->root;
        std::vector<std::filesystem::path> directories = { task.source.parent_path() };

        for (const std::string& directory : include_dirs)
        {
            directories.push_back(root / ToPath(directory));
        }

        std::set<std::filesystem::path> seen = { task.source };
        ScanIncludes(context, task.source, context.Read(task.source), directories, seen);

        const std::filesystem::path& directory = context.GetTemporaryDirectory();
        std::vector<std::string> arguments = { "-target", "spirv", "-profile", "spirv_1_5", "-stage", std::string(stage.slang_stage), "-entry", std::string(stage.entry), "-fvk-use-entrypoint-name" };

        for (const std::filesystem::path& include : directories)
        {
            arguments.insert(arguments.end(), { "-I", ToUtf8(include) });
        }

        arguments.insert(arguments.end(), { "-fvk-t-shift", "0", "0", "-fvk-u-shift", "1", "0", "-fvk-s-shift", "2", "0", "-enable-machine-readable-diagnostics",
                                            "-diagnostic-color", "never", "-o", ToUtf8(directory / "shader.spv"), ToUtf8(task.source) });

        context.Run("slangc", arguments);

        Shader shader;
        shader.stage = stage.stage;
        shader.format = ShaderFormat::SPIRV;
        shader.bytecode = ReadSource(directory / "shader.spv");

        context.Write(ShaderOutputs(task)[0], [&](const auto& path, const Links& links, std::string& error)
        {
            return WriteShader(path, shader, links, error);
        });
    }

    static std::vector<Output> ScriptOutputs(const CompilationTask& task)
    {
        return Single(task, ::Script::AssetName);
    }

    static std::vector<Output> TextureOutputs(const CompilationTask& task)
    {
        return Single(task, ::Bitmap::AssetName);
    }

    static std::vector<Output> AudioOutputs(const CompilationTask& task)
    {
        return Single(task, ::AudioClip::AssetName);
    }

    static std::vector<Output> LevelOutputs(const CompilationTask& task)
    {
        return Single(task, ::Level::AssetName);
    }

    static std::vector<Compiler>& GetCompilerList()
    {
        static std::vector<Compiler> compilers =
        {
            { "ScriptCompilationTool", 1, { ".lua" }, {}, "", {}, ScriptOutputs, CompileScript },
            { "TextureCompilationTool", 1, { ".png", ".jpg", ".jpeg" }, {}, "texture", { "texconv" }, TextureOutputs, CompileTexture },
            { "FontCompilationTool", 1, { ".ttf", ".otf" }, {}, "", { "msdf-atlas-gen" }, FontOutputs, CompileFont },
            { "SpriteSheetCompilationTool", 1, { ".sprites.json" }, {}, "", {}, SpriteSheetOutputs, CompileSpriteSheet },
            { "AudioCompilationTool", 1, { ".wav" }, {}, "audio", {}, AudioOutputs, CompileAudio },
            { "LevelCompilationTool", 1, { ".level.json" }, {}, "", {}, LevelOutputs, CompileLevel },
            { "ShaderCompilationTool", 4, { ".vert.hlsl", ".frag.hlsl", ".comp.hlsl" }, { ".hlsl", ".h" }, "shader", { "slangc" }, ShaderOutputs, CompileShader }
        };

        return compilers;
    }

    bool RegisterCompiler(const Compiler& compiler)
    {
        std::vector<Compiler>& compilers = GetCompilerList();
        const bool taken = std::ranges::any_of(compilers, [&](const Compiler& other)
        {
            const bool shares_pattern = std::ranges::any_of(compiler.patterns, [&](std::string_view pattern)
            {
                return std::ranges::find(other.patterns, pattern) != other.patterns.end();
            });

            return other.name == compiler.name || shares_pattern;
        });

        if (taken || compiler.patterns.empty() || compiler.outputs == nullptr || compiler.compile == nullptr)
        {
            return false;
        }

        compilers.push_back(compiler);
        return true;
    }

    std::span<const Compiler> GetCompilers()
    {
        return GetCompilerList();
    }
}
