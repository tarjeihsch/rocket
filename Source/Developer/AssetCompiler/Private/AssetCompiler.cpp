#include <AssetCompiler.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <format>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>

#include <ECSUtils.h>
#include <Utils/DirectoryWatcher.h>

#include "AssetCompilerUtils.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define NOGDI
#include <Windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

static_assert(sizeof(Vertex) == 60 && offsetof(Vertex, normal) == 12 && offsetof(Vertex, color) == 24 && offsetof(Vertex, uv0) == 28 && offsetof(Vertex, uv1) == 36 && offsetof(Vertex, tangent) == 44);

namespace AssetCompiler
{
    static constexpr std::string_view RulesFile = "AssetRules.json";
    static constexpr std::string_view ReportFile = "CompilationReport.json";
    static constexpr std::string_view CacheFile = "Cache.bin";
    static constexpr std::string_view IgnoredSuffixes[] = { "~", ".tmp", ".swp", ".bak" };
    static constexpr std::string_view ReasonNames[] = { "new", "target_changed", "compiler_changed", "format_changed", "tool_changed", "settings_changed",
                                                        "source_changed", "dependency_changed", "output_missing", "reference_changed", "forced" };
    static constexpr std::string_view StatusNames[] = { "compiled", "up_to_date", "unchanged", "failed" };

    template<typename T>
    static SaveResult Save(const std::filesystem::path& path, T& asset, const Links& links, std::string& error, std::span<const u8> bulk = {})
    {
        const SaveResult result = ::SaveAsset(path, asset, links, bulk);

        if (result == SaveResult::Failed)
        {
            error = std::format("failed to write {}", ToUtf8(path));
        }

        return result;
    }

    static AABB GetBounds(const MeshDesc& mesh, u32 first_index, u32 index_count)
    {
        AABB aabb;
        aabb.min = Vector3((std::numeric_limits<float>::max)());
        aabb.max = Vector3(std::numeric_limits<float>::lowest());

        for (u32 corner = first_index; corner < first_index + index_count; ++corner)
        {
            const Vector3& position = mesh.vertices[mesh.indices[corner]].position;

            for (u32 axis = 0; axis < 3; ++axis)
            {
                aabb.min.data[axis] = (std::min)(aabb.min.data[axis], position.data[axis]);
                aabb.max.data[axis] = (std::max)(aabb.max.data[axis], position.data[axis]);
            }
        }

        return aabb;
    }

    SaveResult WriteBitmap(const std::filesystem::path& path, Bitmap& bitmap, std::span<const u8> texels, const Links& links, std::string& error)
    {
        if (bitmap.format > BitmapFormat::BC7 || texels.empty())
        {
            error = std::format("a bitmap of format {} cannot have {} bytes of texels", static_cast<u32>(bitmap.format), texels.size());
            return SaveResult::Failed;
        }

        if ((static_cast<u32>(bitmap.flags) & ~AllBitmapFlags) != 0)
        {
            error = std::format("a bitmap cannot have the flags {:#x}", static_cast<u32>(bitmap.flags) & ~AllBitmapFlags);
            return SaveResult::Failed;
        }

        bitmap.texels = { 0, texels.size() };

        // The runtime finds each mip by this layout, in the texture upload and in cpu_texels.
        const u64 expected = GetBitmapMipOffset(bitmap, bitmap.mip_count);

        if (bitmap.mip_count == 0 || texels.size() != expected)
        {
            error = std::format("a {}x{} bitmap of format {} with {} mips has {} bytes of texels, not {}", bitmap.width, bitmap.height, static_cast<u32>(bitmap.format), bitmap.mip_count, expected, texels.size());
            return SaveResult::Failed;
        }

        return Save(path, bitmap, links, error, texels);
    }

    SaveResult WriteMaterial(const std::filesystem::path& path, Material& material, const Links& links, std::string& error)
    {
        // The material is written as it lies in memory, so its padding starts zeroed.
        Material asset;
        std::memset(&asset, 0, sizeof(asset));
        asset.parameters.base_color = material.parameters.base_color;
        asset.parameters.emissive = material.parameters.emissive;
        asset.parameters.metallic = material.parameters.metallic;
        asset.parameters.roughness = material.parameters.roughness;
        asset.parameters.normal_scale = material.parameters.normal_scale;
        asset.parameters.occlusion_strength = material.parameters.occlusion_strength;

        MaterialMap Material::* const maps[] = { &Material::base_color_map, &Material::metallic_roughness_map, &Material::normal_map, &Material::occlusion_map, &Material::emissive_map };

        for (u32 index = 0; index < std::size(maps); ++index)
        {
            const MaterialMap& source = material.*maps[index];
            MaterialMap& target = asset.*maps[index];

            if (source.uv_set >= 2 || source.color_space > ColorSpace::SRGB)
            {
                error = std::format("material map {} has UV set {} and color space {}", index, source.uv_set, static_cast<u32>(source.color_space));
                return SaveResult::Failed;
            }

            target.bitmap = source.bitmap;
            target.uv_scale = source.uv_scale;
            target.uv_set = source.uv_set;
            target.color_space = source.color_space;
        }

        return Save(path, asset, links, error);
    }

    SaveResult WriteMesh(const std::filesystem::path& path, const MeshDesc& mesh, const Links& links, std::string& error)
    {
        const u32 vertex_count = static_cast<u32>(mesh.vertices.size());
        const u32 index_count = static_cast<u32>(mesh.indices.size());

        if (vertex_count == 0 || index_count == 0 || index_count % 3 != 0)
        {
            error = std::format("a mesh of {} vertices cannot have {} indices", vertex_count, index_count);
            return SaveResult::Failed;
        }

        const auto out_of_range = [&](u32 index)
        {
            return index >= vertex_count;
        };

        if (std::ranges::any_of(mesh.indices, out_of_range))
        {
            error = std::format("a mesh index is past the {} vertices", vertex_count);
            return SaveResult::Failed;
        }

        Mesh asset;
        asset.aabb = GetBounds(mesh, 0, index_count);
        asset.vertex_count = vertex_count;
        asset.index_count = index_count;

        for (u32 index = 0; index < mesh.submeshes.size(); ++index)
        {
            const Submesh& submesh = mesh.submeshes[index];

            if (submesh.index_count == 0 || static_cast<u64>(submesh.first_index) + submesh.index_count > index_count || submesh.material_slot >= mesh.material_slots.size())
            {
                error = std::format("mesh submesh {} is out of range", index);
                return SaveResult::Failed;
            }

            asset.submeshes.push_back({ submesh.first_index, submesh.index_count, GetBounds(mesh, submesh.first_index, submesh.index_count), submesh.material_slot });
        }

        asset.material_slots = mesh.material_slots;

        const size_t vertex_size = mesh.vertices.size() * sizeof(Vertex);
        std::vector<u8> bulk(vertex_size + mesh.indices.size() * sizeof(u32));
        std::memcpy(bulk.data(), mesh.vertices.data(), vertex_size);
        std::memcpy(bulk.data() + vertex_size, mesh.indices.data(), mesh.indices.size() * sizeof(u32));
        asset.geometry = { 0, bulk.size() };

        return Save(path, asset, links, error, bulk);
    }

    SaveResult WriteFont(const std::filesystem::path& path, Font& font, const Links& links, std::string& error)
    {
        // The font is written as it lies in memory, so its padding starts zeroed.
        Font asset;
        std::memset(&asset, 0, sizeof(asset));
        asset.atlas = font.atlas;
        asset.data = font.data;
        std::memcpy(asset.glyphs, font.glyphs, sizeof(asset.glyphs));

        return Save(path, asset, links, error);
    }

    SaveResult WriteShader(const std::filesystem::path& path, Shader& shader, const Links& links, std::string& error)
    {
        if (shader.stage > ShaderStage::Compute || shader.format != ShaderFormat::SPIRV || shader.bytecode.empty())
        {
            error = std::format("a shader of stage {} and format {} cannot have {} bytes", static_cast<u32>(shader.stage), static_cast<u32>(shader.format), shader.bytecode.size());
            return SaveResult::Failed;
        }

        return Save(path, shader, links, error);
    }

    // Encodes the samples as the clip's compression asks, which the runtime decodes as it reads them.
    SaveResult WriteAudioClip(const std::filesystem::path& path, const AudioClipDesc& clip, const Links& links, std::string& error)
    {
        const u64 frame_count = clip.channel_count != 0 ? clip.samples.size() / clip.channel_count : 0;

        if (clip.channel_count == 0 || clip.channel_count > MaxAudioChannels || clip.sample_rate == 0 || frame_count == 0 || clip.compression > AudioCompression::Qoa)
        {
            error = std::format("a clip of {} channels at {} Hz cannot have {} frames with compression {}", clip.channel_count, clip.sample_rate, frame_count, static_cast<u32>(clip.compression));
            return SaveResult::Failed;
        }

        AudioClip asset;
        asset.sample_rate = clip.sample_rate;
        asset.channel_count = clip.channel_count;
        asset.frame_count = frame_count;
        asset.compression = clip.compression;

        const std::span<const i16> samples(clip.samples.data(), frame_count * clip.channel_count);
        const bool qoa = asset.compression == AudioCompression::Qoa;
        std::vector<u8> bulk(qoa ? GetQoaSize(asset.frame_count, asset.channel_count) : samples.size_bytes());

        if (qoa)
        {
            EncodeQoa(samples, asset.channel_count, bulk);
        }
        else
        {
            std::memcpy(bulk.data(), samples.data(), bulk.size());
        }

        asset.samples = { 0, bulk.size() };

        return Save(path, asset, links, error, bulk);
    }

    SaveResult WriteScript(const std::filesystem::path& path, Script& script, const Links& links, std::string& error)
    {
        return Save(path, script, links, error);
    }

    SaveResult WriteLevel(const std::filesystem::path& path, u32 max_actors, u32 actor_count, std::span<const ECS::ImageComponent> components, const Links& links, std::string& error)
    {
        Level asset;
        MemoryWriter writer(asset.image);

        if (!ECS::WriteImage(writer, max_actors, actor_count, components))
        {
            error = std::format("a level of {} actors does not fit {}", actor_count, max_actors);
            return SaveResult::Failed;
        }

        return Save(path, asset, links, error);
    }

    // The cache file

    static Archive& operator<<(Archive& archive, OutputRecord& record)
    {
        return archive << record.path << record.size << record.digest;
    }

    static Archive& operator<<(Archive& archive, Diagnostic& diagnostic)
    {
        bool located = diagnostic.location.has_value();
        archive << diagnostic.severity << diagnostic.code << diagnostic.message << located;

        if (located)
        {
            std::string file = archive.IsSaving() ? ToUtf8(diagnostic.location->file) : std::string();
            SourceLocation& location = diagnostic.location ? *diagnostic.location : diagnostic.location.emplace();
            archive << file << location.line << location.column;
            location.file = ToPath(file);
        }

        return archive;
    }

    template<typename T, typename Serialize>
    static void SerializeMap(Archive& archive, std::map<std::string, T>& map, Serialize serialize)
    {
        u32 count = static_cast<u32>(map.size());
        archive << count;

        if (archive.IsSaving())
        {
            for (auto& [key, value] : map)
            {
                std::string name = key;
                archive << name;
                serialize(archive, value);
            }

            return;
        }

        map.clear();

        for (u32 index = 0; index < count && !archive.IsError(); ++index)
        {
            std::string name;
            T value{};
            archive << name;
            serialize(archive, value);
            map.emplace(std::move(name), std::move(value));
        }
    }

    static void SerializeText(Archive& archive, std::string& text)
    {
        archive << text;
    }

    static Archive& operator<<(Archive& archive, CacheRecord& record)
    {
        CacheKey& key = record.key;
        archive << key.source << key.settings << key.compiler << key.target;
        SerializeMap(archive, key.dependencies, SerializeText);
        SerializeMap(archive, key.formats, SerializeText);
        SerializeMap(archive, key.tools, SerializeText);

        return archive << record.outputs << record.references << record.diagnostics;
    }

    struct FileDigest
    {
        i64 time = 0;
        u64 size = 0;
        std::string digest;
    };

    // The records of the last cook by source, and the digest of each file it read, kept with
    // the time and size the file had, so an untouched file is not read again.
    class CompilationCache
    {
    public:
        static constexpr u32 Magic = 0x48434B43u;
        static constexpr u32 Version = 1;

        explicit CompilationCache(const std::filesystem::path& directory)
            : directory(directory)
        {
            std::vector<u8> data;
            const std::filesystem::path path = directory / CacheFile;

            if (!TryLoadFile(path, data))
            {
                return;
            }

            MemoryReader reader(data);

            if (!Serialize(reader) || reader.IsError())
            {
                records.clear();
                digests.clear();
                warnings.push_back({ Severity::Warning, "CK9001", "ignoring the unreadable cache file", SourceLocation{ path } });
            }
        }

        std::string Digest(const std::filesystem::path& path)
        {
            std::error_code error;
            const auto time = std::filesystem::last_write_time(path, error);
            const u64 size = error ? 0 : std::filesystem::file_size(path, error);

            if (error)
            {
                return "";
            }

            const std::string key = ToUtf8(path);
            const i64 ticks = time.time_since_epoch().count();

            {
                const std::lock_guard lock(mutex);

                if (const auto found = digests.find(key); found != digests.end() && found->second.time == ticks && found->second.size == size)
                {
                    return found->second.digest;
                }
            }

            std::vector<u8> data;

            if (!TryLoadFile(path, data))
            {
                return "";
            }

            const std::string digest = AssetCompiler::Digest(data);
            const std::lock_guard lock(mutex);
            digests[key] = { ticks, size, digest };

            return digest;
        }

        void Save()
        {
            std::vector<u8> data;
            MemoryWriter writer(data);
            Serialize(writer);

            SaveFileAtomic(directory / CacheFile, data);
        }

        std::map<std::string, CacheRecord> records;
        std::vector<Diagnostic> warnings;
        std::mutex mutex;

    private:
        bool Serialize(Archive& archive)
        {
            u32 magic = Magic;
            u32 version = Version;
            archive << magic << version;

            if (magic != Magic || version != Version)
            {
                return false;
            }

            SerializeMap(archive, records, [](Archive& archive, CacheRecord& record)
            {
                archive << record;
            });
            SerializeMap(archive, digests, [](Archive& archive, FileDigest& digest)
            {
                archive << digest.time << digest.size << digest.digest;
            });

            return true;
        }

        std::filesystem::path directory;
        std::map<std::string, FileDigest> digests;
    };

    // Holds the lock file of the cache folder, so two cooks of one folder take turns.
    class CacheLock
    {
    public:
        explicit CacheLock(const std::filesystem::path& directory)
        {
            std::filesystem::create_directories(directory);
            const std::filesystem::path path = directory / "AssetCompiler.lock";

#if defined(_WIN32)
            handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            OVERLAPPED overlapped = {};

            if (handle != INVALID_HANDLE_VALUE)
            {
                LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &overlapped);
            }
#else
            handle = open(path.c_str(), O_RDWR | O_CREAT, 0644);

            if (handle >= 0)
            {
                flock(handle, LOCK_EX);
            }
#endif
        }

        ~CacheLock()
        {
#if defined(_WIN32)
            if (handle != INVALID_HANDLE_VALUE)
            {
                OVERLAPPED overlapped = {};
                UnlockFileEx(handle, 0, 1, 0, &overlapped);
                CloseHandle(handle);
            }
#else
            if (handle >= 0)
            {
                flock(handle, LOCK_UN);
                close(handle);
            }
#endif
        }

        CacheLock(const CacheLock&) = delete;
        CacheLock& operator=(const CacheLock&) = delete;

    private:
#if defined(_WIN32)
        HANDLE handle = INVALID_HANDLE_VALUE;
#else
        int handle = -1;
#endif
    };

    // Reporting

    static std::string FormatLocation(const Diagnostic& diagnostic)
    {
        if (!diagnostic.location)
        {
            return "rocket";
        }

        const SourceLocation& location = *diagnostic.location;
        const std::string position = location.column != 0 ? std::format("({},{})", location.line, location.column) : location.line != 0 ? std::format("({})", location.line) : "";

        return ToUtf8(location.file) + position;
    }

    static void Print(const std::string& line)
    {
        std::fputs((line + "\n").c_str(), stderr);
        std::fflush(stderr);
    }

    static void PrintDiagnostic(const Diagnostic& diagnostic)
    {
        constexpr std::string_view Severities[] = { "message", "warning", "error" };
        const std::string code = diagnostic.code.empty() ? "" : " " + diagnostic.code;

        Print(std::format("{}: {}{}: {}", FormatLocation(diagnostic), Severities[static_cast<size_t>(diagnostic.severity)], code, diagnostic.message));
    }

    static void PrintTask(const TaskRecord& record, bool replay)
    {
        if (record.status != Status::UpToDate || replay)
        {
            std::ranges::for_each(record.diagnostics, PrintDiagnostic);
        }

        if (record.status != Status::UpToDate)
        {
            std::string reason = record.reason ? std::string(ReasonNames[static_cast<size_t>(*record.reason)]) : "";
            std::ranges::replace(reason, '_', ' ');

            Print(std::format("{} {} ({}{}, {:.2f} s)", record.status == Status::Failed ? "Failed" : "Compiled", record.source, reason, record.detail.empty() ? "" : ": " + record.detail, record.duration));
        }
    }

    static void PrintSummary(const std::vector<TaskRecord>& records, double duration)
    {
        std::vector<const TaskRecord*> compiled;
        std::vector<const OutputRecord*> outputs;
        size_t failed = 0;

        for (const TaskRecord& record : records)
        {
            failed += record.status == Status::Failed;

            if (record.status == Status::Compiled)
            {
                compiled.push_back(&record);
                std::ranges::transform(record.outputs, std::back_inserter(outputs), [](const OutputRecord& output)
                {
                    return &output;
                });
            }
        }

        Print(std::format("Compilation finished in {:.2f} s: {} compiled, {} up to date, {} failed", duration, compiled.size(), records.size() - compiled.size() - failed, failed));

        if (compiled.empty())
        {
            return;
        }

        std::ranges::stable_sort(compiled, std::greater<>(), &TaskRecord::duration);
        std::ranges::stable_sort(outputs, std::greater<>(), &OutputRecord::size);

        std::string slowest;
        std::string largest;

        for (size_t index = 0; index < (std::min<size_t>)(5, compiled.size()); ++index)
        {
            slowest += std::format("{}{} {:.2f} s", index > 0 ? ", " : "", compiled[index]->source, compiled[index]->duration);
        }

        for (size_t index = 0; index < (std::min<size_t>)(5, outputs.size()); ++index)
        {
            largest += std::format("{}{} {:.1f} KiB", index > 0 ? ", " : "", outputs[index]->path, outputs[index]->size / 1024.0);
        }

        Print("Slowest: " + slowest);
        Print("Largest: " + largest);
    }

    static std::string JsonList(const std::vector<std::string>& items, std::string_view indent)
    {
        if (items.empty())
        {
            return "[]";
        }

        std::string text = "[";

        for (size_t index = 0; index < items.size(); ++index)
        {
            text += std::format("{}\n{}  {}", index > 0 ? "," : "", indent, items[index]);
        }

        return text + std::format("\n{}]", indent);
    }

    // The cook

    struct Candidate
    {
        const Compiler* compiler;
        CompilationTask task;
        std::vector<Output> outputs;
    };

    struct Job
    {
        const Candidate* candidate;
        CacheKey key;
        Reason reason;
        std::string detail;
    };

    class Driver
    {
    public:
        explicit Driver(const CookSettings& input)
            : settings(input)
        {
            std::error_code error;
            const auto resolve = [&](std::filesystem::path& path)
            {
                path = path.empty() ? path : std::filesystem::weakly_canonical(std::filesystem::absolute(path), error);
            };

            for (Mount& mount : settings.mounts)
            {
                resolve(mount.root);
            }

            for (std::filesystem::path* path : { &settings.output, &settings.cache, &settings.package, &settings.schema })
            {
                resolve(*path);
            }

            const auto found = std::ranges::find(Targets, std::string_view(settings.target), &Target::name);

            if (found == std::end(Targets))
            {
                throw Fail("CK9001", std::format("unknown target '{}'", settings.target));
            }

            target = &*found;
        }

        CookResult Cook(bool force, bool replay)
        {
            const auto started = std::chrono::steady_clock::now();
            errors = 0;

            const CacheLock lock(settings.cache);
            CompilationCache cache(settings.cache);
            std::vector<Diagnostic> diagnostics = cache.warnings;
            std::optional<Schema> schema;
            std::set<std::string, std::less<>> sections;

            for (const Compiler& compiler : GetCompilers())
            {
                if (!compiler.section.empty())
                {
                    sections.emplace(compiler.section);
                }
            }

            rules.clear();

            try
            {
                for (const Mount& mount : settings.mounts)
                {
                    rules[mount.name] = LoadRules(mount.root, sections);
                }

                if (!settings.schema.empty())
                {
                    schema = ReadSchema(settings.schema);
                }
            }
            catch (const CompilationError& error)
            {
                rules.clear();
                diagnostics.insert(diagnostics.end(), error.diagnostics.begin(), error.diagnostics.end());
            }

            for (const Mount& mount : settings.mounts)
            {
                rules.try_emplace(mount.name);
            }

            Plan(diagnostics);

            const bool valid = std::ranges::none_of(diagnostics, [](const Diagnostic& diagnostic)
            {
                return diagnostic.severity == Severity::Error;
            });

            if (valid)
            {
                RemoveOrphans(settings.output, diagnostics);
            }

            std::ranges::for_each(diagnostics, [&](const Diagnostic& diagnostic)
            {
                Emit(diagnostic);
            });
            std::erase_if(cache.records, [&](const auto& entry)
            {
                return !candidates.contains(entry.first);
            });

            const CookState state{ settings, *target, outputs, rules, schema ? &*schema : nullptr };
            std::vector<TaskRecord> records = CompileAll(state, cache, force, replay);

            if (valid)
            {
                std::vector<std::string> cooked;
                std::error_code error;

                for (const auto& [path, owner] : outputs)
                {
                    if (std::filesystem::is_regular_file(settings.output / ToPath(path), error))
                    {
                        cooked.push_back(path);
                    }
                }

                std::string message;

                if (::SaveRegistry(settings.output, cooked, message) == SaveResult::Failed || (!settings.package.empty() && SavePackage(settings.output, settings.package, message) == SaveResult::Failed))
                {
                    Emit({ Severity::Error, "CK5002", message, SourceLocation{ settings.output / "Assets.manifest" } });
                }
            }

            cache.Save();
            Report(records, std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());

            const bool succeeded = errors == 0 && std::ranges::none_of(records, [](const TaskRecord& record)
            {
                return record.status == Status::Failed;
            });

            return { succeeded, std::move(records) };
        }

        CookSettings settings;

    private:
        void Emit(const Diagnostic& diagnostic)
        {
            errors += diagnostic.severity == Severity::Error;
            PrintDiagnostic(diagnostic);
        }

        static bool EndsWithLowered(std::string_view name, std::string_view suffix)
        {
            return name.size() >= suffix.size() && std::ranges::equal(name.substr(name.size() - suffix.size()), suffix, [](char a, char b)
            {
                return std::tolower(static_cast<u8>(a)) == std::tolower(static_cast<u8>(b));
            });
        }

        // The compiler with the longest pattern that ends the name, and that pattern.
        static std::pair<const Compiler*, std::string_view> Match(std::string_view name)
        {
            std::pair<const Compiler*, std::string_view> best = { nullptr, {} };

            for (const Compiler& compiler : GetCompilers())
            {
                for (const std::string_view pattern : compiler.patterns)
                {
                    if (EndsWithLowered(name, pattern) && (best.first == nullptr || pattern.size() > best.second.size()))
                    {
                        best = { &compiler, pattern };
                    }
                }
            }

            return best;
        }

        // The files and folders of the directory, sorted, without the hidden ones.
        static std::pair<std::vector<std::filesystem::path>, std::vector<std::filesystem::path>> List(const std::filesystem::path& directory)
        {
            std::vector<std::filesystem::path> files;
            std::vector<std::filesystem::path> directories;
            std::error_code error;

            for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(directory, error))
            {
                (entry.is_directory(error) ? directories : files).push_back(entry.path());
            }

            std::ranges::sort(files);
            std::ranges::sort(directories);

            return { files, directories };
        }

        void Walk(const Mount& mount, const std::filesystem::path& directory, std::vector<Diagnostic>& diagnostics)
        {
            const auto [files, directories] = List(directory);

            for (const std::filesystem::path& path : files)
            {
                const std::string name = ToUtf8(path.filename());

                const auto ignored = [&](std::string_view suffix)
                {
                    return name.ends_with(suffix);
                };

                if (name.starts_with('.') || name == RulesFile || std::ranges::any_of(IgnoredSuffixes, ignored))
                {
                    continue;
                }

                const auto [compiler, pattern] = Match(name);

                if (compiler == nullptr)
                {
                    const bool companion = std::ranges::any_of(GetCompilers(), [&](const Compiler& other)
                    {
                        return std::ranges::any_of(other.companions, [&](std::string_view suffix)
                        {
                            return EndsWithLowered(name, suffix);
                        });
                    });

                    if (!companion)
                    {
                        diagnostics.push_back({ Severity::Warning, "CK2002", "no compiler handles this file", SourceLocation{ path } });
                    }

                    continue;
                }

                // A mount names the paths cooked from its root, so Game/Scripts/Main.lua is
                // cooked to Game/Scripts/Main.script, and no two mounts cook the same path.
                const std::string relative = ToGenericUtf8(std::filesystem::relative(path, mount.root));
                const std::string name_in_cook = mount.name + "/" + relative;
                CompilationTask task{ path, mount.name, relative, name_in_cook.substr(0, name_in_cook.size() - pattern.size()) };

                try
                {
                    candidates[name_in_cook] = { compiler, task, compiler->outputs(task) };
                }
                catch (const CompilationError& error)
                {
                    diagnostics.insert(diagnostics.end(), error.diagnostics.begin(), error.diagnostics.end());
                }
                catch (const std::exception& error)
                {
                    diagnostics.push_back({ Severity::Error, "CK9001", error.what(), SourceLocation{ path } });
                }
            }

            for (const std::filesystem::path& child : directories)
            {
                if (!ToUtf8(child.filename()).starts_with('.'))
                {
                    Walk(mount, child, diagnostics);
                }
            }
        }

        void Plan(std::vector<Diagnostic>& diagnostics)
        {
            candidates.clear();
            outputs.clear();

            for (const Mount& mount : settings.mounts)
            {
                Walk(mount, mount.root, diagnostics);
            }

            std::map<std::string, std::vector<std::string>> claims;

            for (const auto& [source, candidate] : candidates)
            {
                for (const Output& output : candidate.outputs)
                {
                    claims[output.path].push_back(source);
                }
            }

            std::set<std::string> excluded;

            for (const auto& [path, sources] : claims)
            {
                if (sources.size() < 2)
                {
                    continue;
                }

                std::string names;

                for (const std::string& source : sources)
                {
                    names += (names.empty() ? "" : ", ") + source;
                }

                for (const std::string& source : sources)
                {
                    excluded.insert(source);
                    diagnostics.push_back({ Severity::Error, "CK5001", std::format("{} is compiled by {}", path, names), SourceLocation{ candidates.at(source).task.source } });
                }
            }

            std::erase_if(candidates, [&](const auto& entry)
            {
                return excluded.contains(entry.first);
            });

            for (const auto& [source, candidate] : candidates)
            {
                for (const Output& output : candidate.outputs)
                {
                    outputs[output.path] = { output.kind, source };
                }
            }
        }

        // Deletes the cooked files no source cooks any more, and the folders left empty.
        void RemoveOrphans(const std::filesystem::path& directory, std::vector<Diagnostic>& diagnostics)
        {
            const auto [files, directories] = List(directory);
            std::error_code error;

            for (const std::filesystem::path& child : directories)
            {
                RemoveOrphans(child, diagnostics);
            }

            for (const std::filesystem::path& path : files)
            {
                const std::string relative = ToGenericUtf8(std::filesystem::relative(path, settings.output));

                if (FindAssetKind(relative) != nullptr && !outputs.contains(relative) && !std::filesystem::remove(path, error) && error)
                {
                    diagnostics.push_back({ Severity::Warning, "CK9001", std::format("cannot delete the orphan: {}", error.message()), SourceLocation{ path } });
                }
            }

            if (directory != settings.output && std::filesystem::is_empty(directory, error))
            {
                std::filesystem::remove(directory, error);
            }
        }

        CacheKey Key(const Candidate& candidate, const CacheRecord* previous, CompilationCache& cache) const
        {
            CacheKey key;
            key.source = cache.Digest(candidate.task.source);
            key.settings = FingerprintSettings(rules.at(candidate.task.mount), candidate.task.relative, candidate.compiler->section);
            key.compiler = std::format("{}:{}", candidate.compiler->name, candidate.compiler->version);
            key.target = std::string(target->name);

            for (const auto& [path, digest] : previous != nullptr ? previous->key.dependencies : std::map<std::string, std::string>())
            {
                key.dependencies[path] = cache.Digest(ToPath(path));
            }

            for (const Output& output : candidate.outputs)
            {
                key.formats[std::string(GetAssetKindInfo(output.kind).name)] = std::to_string(GetAssetKindInfo(output.kind).version);
            }

            for (const std::string_view tool : candidate.compiler->tools)
            {
                key.tools[std::string(tool)] = FindTool(settings.tools, tool).digest;
            }

            return key;
        }

        std::optional<std::pair<Reason, std::string>> Stale(const CacheRecord* previous, const CacheKey& key, bool force) const
        {
            if (force)
            {
                return std::pair(Reason::Forced, std::string());
            }

            if (auto reason = Explain(previous != nullptr ? &previous->key : nullptr, key))
            {
                return reason;
            }

            std::error_code error;

            for (const OutputRecord& output : previous->outputs)
            {
                const std::filesystem::path path = settings.output / ToPath(output.path);

                if (!std::filesystem::is_regular_file(path, error) || std::filesystem::file_size(path, error) != output.size)
                {
                    return std::pair(Reason::OutputMissing, output.path);
                }
            }

            for (const std::string& reference : previous->references)
            {
                const auto planned = outputs.find(reference);
                const AssetKindInfo* kind = FindAssetKind(reference);

                if (planned == outputs.end() || kind == nullptr || planned->second.first != kind->kind)
                {
                    return std::pair(Reason::ReferenceChanged, reference);
                }
            }

            return std::nullopt;
        }

        std::vector<TaskRecord> CompileAll(const CookState& state, CompilationCache& cache, bool force, bool replay)
        {
            std::vector<TaskRecord> records;
            std::vector<Job> jobs;

            for (const auto& [source, candidate] : candidates)
            {
                const auto found = cache.records.find(source);
                const CacheRecord* previous = found != cache.records.end() ? &found->second : nullptr;
                CacheKey key;

                try
                {
                    key = Key(candidate, previous, cache);
                }
                catch (const CompilationError& error)
                {
                    cache.records.erase(source);
                    records.push_back({ source, std::string(candidate.compiler->name), Status::Failed, Reason::ToolChanged, "", 0.0, 0.0, {}, {}, error.diagnostics });
                    PrintTask(records.back(), replay);
                    continue;
                }

                if (auto stale = Stale(previous, key, force))
                {
                    jobs.push_back({ &candidate, std::move(key), stale->first, std::move(stale->second) });
                }
                else
                {
                    records.push_back({ source, std::string(candidate.compiler->name), Status::UpToDate, std::nullopt, "", 0.0, 0.0, previous->outputs, previous->references, previous->diagnostics });
                    PrintTask(records.back(), replay);
                }
            }

            const std::function<std::string(const std::filesystem::path&)> digest = [&](const std::filesystem::path& path)
            {
                return cache.Digest(path);
            };
            const u32 threads = (std::min)(settings.jobs != 0 ? settings.jobs : (std::max)(1u, std::thread::hardware_concurrency()), static_cast<u32>(jobs.size()));
            std::atomic<size_t> next = 0;
            std::mutex mutex;

            const auto work = [&]
            {
                for (size_t index; (index = next++) < jobs.size();)
                {
                    auto [record, cache_record] = Compile(state, jobs[index], digest);
                    const std::lock_guard lock(mutex);

                    if (cache_record)
                    {
                        cache.records[record.source] = std::move(*cache_record);
                    }
                    else
                    {
                        cache.records.erase(record.source);
                    }

                    PrintTask(record, replay);
                    records.push_back(std::move(record));
                }
            };

            {
                std::vector<std::jthread> helpers;

                for (u32 helper = 1; helper < threads; ++helper)
                {
                    helpers.emplace_back(work);
                }

                work();
            }

            return records;
        }

        std::pair<TaskRecord, std::optional<CacheRecord>> Compile(const CookState& state, const Job& job, const std::function<std::string(const std::filesystem::path&)>& digest) const
        {
            const auto started = std::chrono::steady_clock::now();
            const Candidate& candidate = *job.candidate;
            const CompilationTask& task = candidate.task;
            CompilationContext context(state, *candidate.compiler, task, candidate.outputs, digest);
            std::vector<Diagnostic> failure;

            try
            {
                candidate.compiler->compile(task, context);

                std::string missing;

                for (const Output& output : candidate.outputs)
                {
                    missing += context.records.contains(output.path) ? "" : (missing.empty() ? "" : ", ") + output.path;
                }

                if (!missing.empty())
                {
                    throw Fail("CK9001", std::format("{} did not write {}", candidate.compiler->name, missing), SourceLocation{ task.source });
                }
            }
            catch (const CompilationError& error)
            {
                failure = error.diagnostics;
            }
            catch (const std::exception& error)
            {
                failure = { { Severity::Error, "CK9001", error.what(), SourceLocation{ task.source } } };
            }

            std::vector<Diagnostic> diagnostics = context.diagnostics;
            diagnostics.insert(diagnostics.end(), failure.begin(), failure.end());

            // A diagnostic about no file in particular is about the source.
            for (Diagnostic& diagnostic : diagnostics)
            {
                if (!diagnostic.location)
                {
                    diagnostic.location = SourceLocation{ task.source };
                }
            }

            // A changed dependency under the mount is named by its path in it.
            const std::filesystem::path& root = std::ranges::find(settings.mounts, task.mount, &Mount::name)->root;
            const std::filesystem::path detail_path = ToPath(job.detail);
            const std::filesystem::path relative = job.detail.empty() ? std::filesystem::path() : detail_path.lexically_relative(root);
            const bool inside = !relative.empty() && !relative.native().starts_with(std::filesystem::path("..").native()) && detail_path.is_absolute();
            const std::string detail = inside ? ToGenericUtf8(relative) : job.detail;

            TaskRecord record{ task.GetName(), std::string(candidate.compiler->name), Status::Failed, job.reason, detail,
                               std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(), context.tool_duration, {}, {}, diagnostics };

            if (!failure.empty())
            {
                return { std::move(record), std::nullopt };
            }

            for (const Output& output : candidate.outputs)
            {
                record.outputs.push_back(context.records.at(output.path));
            }

            record.references.assign(context.references.begin(), context.references.end());
            const auto unchanged = [](const auto& entry)
            {
                return entry.second;
            };

            record.status = std::ranges::all_of(context.unchanged, unchanged) ? Status::Unchanged : Status::Compiled;

            CacheRecord cache_record{ job.key, record.outputs, record.references, diagnostics };
            cache_record.key.dependencies = context.dependencies;

            return { std::move(record), std::move(cache_record) };
        }

        // Writes CompilationReport.json, which lists every task and, when the rules name the
        // roots the game loads, the cooked files nothing reached from a root references.
        void Report(std::vector<TaskRecord>& records, double duration)
        {
            std::ranges::sort(records, {}, &TaskRecord::source);

            std::map<std::string, const TaskRecord*> owners;
            std::vector<std::string> roots;

            for (const TaskRecord& record : records)
            {
                for (const OutputRecord& output : record.outputs)
                {
                    owners[output.path] = &record;
                }
            }

            for (const auto& [mount, mount_rules] : rules)
            {
                for (const std::string& root : mount_rules.roots)
                {
                    roots.push_back(mount + "/" + root);
                }
            }

            std::vector<std::string> pending;
            std::set<std::string> reached;

            for (const TaskRecord& record : records)
            {
                const auto matches = [&](const std::string& root)
                {
                    return MatchGlob(record.source, root);
                };

                if (std::ranges::any_of(roots, matches))
                {
                    std::ranges::transform(record.outputs, std::back_inserter(pending), &OutputRecord::path);
                }
            }

            while (!pending.empty())
            {
                std::string path = std::move(pending.back());
                pending.pop_back();

                if (reached.insert(path).second && owners.contains(path))
                {
                    pending.insert(pending.end(), owners[path]->references.begin(), owners[path]->references.end());
                }
            }

            std::vector<std::string> tasks;
            std::vector<std::string> unreferenced;
            std::string counts;

            for (const TaskRecord& record : records)
            {
                std::vector<std::string> output_items;
                std::vector<std::string> reference_items;
                std::vector<std::string> diagnostic_items;

                for (const OutputRecord& output : record.outputs)
                {
                    output_items.push_back(std::format("{{\"path\": {}, \"size\": {}, \"digest\": {}}}", QuoteJson(output.path), output.size, QuoteJson(output.digest)));
                }

                std::ranges::transform(record.references, std::back_inserter(reference_items), QuoteJson);
                std::ranges::transform(record.diagnostics, std::back_inserter(diagnostic_items), [](const Diagnostic& diagnostic)
                {
                    return QuoteJson(std::format("{}: {}: {}", FormatLocation(diagnostic), diagnostic.code, diagnostic.message));
                });

                tasks.push_back(std::format("{{\n      \"source\": {},\n      \"compiler\": {},\n      \"status\": \"{}\",\n      \"reason\": {},\n      \"detail\": {},\n      \"duration\": {},\n      \"tool_duration\": {},\n      \"outputs\": {},\n      \"references\": {},\n      \"diagnostics\": {}\n    }}",
                    QuoteJson(record.source), QuoteJson(record.compiler), StatusNames[static_cast<size_t>(record.status)], record.reason ? QuoteJson(std::string(ReasonNames[static_cast<size_t>(*record.reason)])) : "null",
                    QuoteJson(record.detail), record.duration, record.tool_duration, JsonList(output_items, "      "), JsonList(reference_items, "      "), JsonList(diagnostic_items, "      ")));
            }

            for (size_t status = 0; status < std::size(StatusNames); ++status)
            {
                counts += std::format("{}\n    \"{}\": {}", status > 0 ? "," : "", StatusNames[status], std::ranges::count(records, static_cast<Status>(status), &TaskRecord::status));
            }

            for (const auto& [path, owner] : owners)
            {
                if (!roots.empty() && !reached.contains(path))
                {
                    unreferenced.push_back(QuoteJson(path));
                }
            }

            const std::string report = std::format("{{\n  \"target\": {},\n  \"duration\": {:.3f},\n  \"counts\": {{{}\n  }},\n  \"tasks\": {},\n  \"unreferenced\": {}\n}}\n",
                QuoteJson(std::string(target->name)), duration, counts, JsonList(tasks, "  "), JsonList(unreferenced, "  "));

            SaveFileAtomic(settings.cache / ReportFile, std::span(reinterpret_cast<const u8*>(report.data()), report.size()));
            PrintSummary(records, duration);
        }

        const Target* target = nullptr;
        std::map<std::string, Rules, std::less<>> rules;
        std::map<std::string, Candidate> candidates;
        PlannedOutputs outputs;
        u32 errors = 0;
    };

    CookResult Cook(const CookSettings& settings)
    {
        Driver driver(settings);

        return driver.Cook(settings.force, true);
    }

    void Watch(const CookSettings& settings)
    {
        constexpr auto PollInterval = std::chrono::milliseconds(50);
        constexpr auto SettleTime = std::chrono::milliseconds(100);

        Driver driver(settings);
        std::vector<std::unique_ptr<DirectoryWatcher>> watchers;

        for (const Mount& mount : driver.settings.mounts)
        {
            watchers.push_back(std::make_unique<DirectoryWatcher>(mount.root));
        }

        driver.Cook(settings.force, true);

        // A change cooks once the files have been still for a moment, so a save that writes
        // several files cooks them together.
        std::optional<std::chrono::steady_clock::time_point> changed_at;

        for (;;)
        {
            std::this_thread::sleep_for(PollInterval);

            const bool changed = std::ranges::count_if(watchers, [](const std::unique_ptr<DirectoryWatcher>& watcher)
            {
                const bool written = !watcher->TakeChanges().empty();
                return !watcher->TakeRemovals().empty() || written;
            }) > 0;

            if (changed)
            {
                changed_at = std::chrono::steady_clock::now();
            }
            else if (changed_at && std::chrono::steady_clock::now() - *changed_at >= SettleTime)
            {
                changed_at.reset();
                driver.Cook(false, false);
            }
        }
    }
}
