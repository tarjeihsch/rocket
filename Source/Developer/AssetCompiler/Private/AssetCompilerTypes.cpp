#include <AssetCompilerTypes.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <iterator>
#include <set>
#include <tuple>

#include <ECSTypes.h>
#include <Utils/File.h>

#include "AssetCompilerUtils.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#include <stb_image.h>

namespace AssetCompiler
{
    static u32 ReadU32(std::span<const u8> data, size_t offset)
    {
        return data[offset] | data[offset + 1] << 8 | data[offset + 2] << 16 | static_cast<u32>(data[offset + 3]) << 24;
    }

    static u16 ReadU16(std::span<const u8> data, size_t offset)
    {
        return static_cast<u16>(data[offset] | data[offset + 1] << 8);
    }

    CompilationError::CompilationError(std::vector<Diagnostic> diagnostics)
        : diagnostics(std::move(diagnostics))
    {
        for (const Diagnostic& diagnostic : this->diagnostics)
        {
            message += (message.empty() ? "" : "; ") + diagnostic.message;
        }
    }

    const char* CompilationError::what() const noexcept
    {
        return message.c_str();
    }

    CompilationError Fail(std::string code, std::string message, std::optional<SourceLocation> location)
    {
        return CompilationError({ { Severity::Error, std::move(code), std::move(message), std::move(location) } });
    }

    bool JsonNode::IsNumber() const
    {
        return type == Type::Integer || type == Type::Number;
    }

    double JsonNode::AsNumber() const
    {
        return type == Type::Integer ? static_cast<double>(integer) : number;
    }

    const JsonNode* JsonNode::Find(std::string_view key) const
    {
        if (type != Type::Object)
        {
            return nullptr;
        }

        for (size_t index = keys.size(); index-- > 0;)
        {
            if (keys[index] == key)
            {
                return &items[index];
            }
        }

        return nullptr;
    }

    SourceLocation JsonDocument::Locate(const JsonNode& node) const
    {
        return { path, node.line, node.column };
    }

    CompilationError JsonDocument::Fail(std::string code, std::string message, const JsonNode& node) const
    {
        return AssetCompiler::Fail(std::move(code), std::move(message), Locate(node));
    }

    namespace
    {
        // Reads JSON as the sources are written, and puts the line and column of each value
        // on it, counting columns in characters.
        class JsonReader
        {
        public:
            JsonReader(std::string_view text, const std::filesystem::path& path)
                : text(text)
                , path(path)
            {
                line_starts.push_back(0);

                for (size_t index = 0; index < text.size(); ++index)
                {
                    if (text[index] == '\n')
                    {
                        line_starts.push_back(index + 1);
                    }
                }
            }

            SourceLocation Locate(size_t at) const
            {
                const u32 line = static_cast<u32>(std::upper_bound(line_starts.begin(), line_starts.end(), at) - line_starts.begin());
                const std::string_view before = text.substr(line_starts[line - 1], at - line_starts[line - 1]);
                const auto starts_character = [](char character)
                {
                    return (static_cast<u8>(character) & 0xC0) != 0x80;
                };

                const u32 column = static_cast<u32>(std::ranges::count_if(before, starts_character)) + 1;

                return { path, line, column };
            }

            CompilationError Error(const std::string& message, size_t at) const
            {
                return AssetCompiler::Fail("CK2001", message, Locate(at));
            }

            // The next character after the whitespace, or -1 at the end.
            int Skip()
            {
                while (offset < text.size() && (text[offset] == ' ' || text[offset] == '\t' || text[offset] == '\n' || text[offset] == '\r'))
                {
                    ++offset;
                }

                return offset < text.size() ? static_cast<u8>(text[offset]) : -1;
            }

            void Expect(std::string_view characters)
            {
                const int character = Skip();

                if (character < 0 || characters.find(static_cast<char>(character)) == std::string_view::npos)
                {
                    throw Error(std::format("expected one of '{}'", characters), offset);
                }

                ++offset;
            }

            JsonNode Value()
            {
                const int character = Skip();
                const SourceLocation where = Locate(offset);

                JsonNode node;
                node.line = where.line;
                node.column = where.column;

                if (character == '{' || character == '[')
                {
                    const bool object = character == '{';
                    const char end = object ? '}' : ']';
                    node.type = object ? JsonNode::Type::Object : JsonNode::Type::Array;
                    ++offset;

                    if (Skip() == end)
                    {
                        ++offset;
                        return node;
                    }

                    for (;;)
                    {
                        if (object)
                        {
                            if (Skip() != '"')
                            {
                                throw Error("expected a string key", offset);
                            }

                            node.keys.push_back(String());
                            Expect(":");
                        }

                        node.items.push_back(Value());

                        Expect(object ? ",}" : ",]");

                        if (text[offset - 1] == end)
                        {
                            return node;
                        }
                    }
                }

                if (character == '"')
                {
                    node.type = JsonNode::Type::String;
                    node.string = String();
                    return node;
                }

                if (const size_t length = NumberLength(); length > 0)
                {
                    const std::string number(text.substr(offset, length));
                    const bool fraction = number.find_first_of(".eE") != std::string::npos;
                    offset += length;

                    // An integer too large for 64 bits is kept as a number.
                    if (!fraction && std::from_chars(number.data(), number.data() + number.size(), node.integer).ec == std::errc())
                    {
                        node.type = JsonNode::Type::Integer;
                        return node;
                    }

                    node.type = JsonNode::Type::Number;
                    node.number = std::strtod(number.c_str(), nullptr);
                    return node;
                }

                for (const auto& [word, type, value] : { std::tuple("true", JsonNode::Type::Boolean, true), std::tuple("false", JsonNode::Type::Boolean, false), std::tuple("null", JsonNode::Type::Null, false) })
                {
                    if (text.substr(offset).starts_with(word))
                    {
                        offset += std::strlen(word);
                        node.type = type;
                        node.boolean = value;
                        return node;
                    }
                }

                throw Error(character < 0 ? "unexpected end of file" : std::format("unexpected character '{}'", static_cast<char>(character)), offset);
            }

            size_t offset = 0;

        private:
            static bool IsDigit(char character)
            {
                return character >= '0' && character <= '9';
            }

            size_t Digits(size_t at) const
            {
                size_t end = at;

                while (end < text.size() && IsDigit(text[end]))
                {
                    ++end;
                }

                return end - at;
            }

            // The length of the number at the offset: -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?
            size_t NumberLength() const
            {
                size_t end = offset + (offset < text.size() && text[offset] == '-');

                if (end >= text.size() || !IsDigit(text[end]))
                {
                    return 0;
                }

                end += text[end] == '0' ? 1 : Digits(end);

                if (end + 1 < text.size() && text[end] == '.' && IsDigit(text[end + 1]))
                {
                    end += 1 + Digits(end + 1);
                }

                if (end < text.size() && (text[end] == 'e' || text[end] == 'E'))
                {
                    const size_t sign = end + 1 + (end + 1 < text.size() && (text[end + 1] == '+' || text[end + 1] == '-'));

                    if (const size_t digits = Digits(sign); digits > 0)
                    {
                        end = sign + digits;
                    }
                }

                return end - offset;
            }

            static void AppendUtf8(std::string& result, u32 code)
            {
                if (code < 0x80)
                {
                    result += static_cast<char>(code);
                }
                else if (code < 0x800)
                {
                    result += static_cast<char>(0xC0 | code >> 6);
                    result += static_cast<char>(0x80 | (code & 0x3F));
                }
                else if (code < 0x10000)
                {
                    result += static_cast<char>(0xE0 | code >> 12);
                    result += static_cast<char>(0x80 | (code >> 6 & 0x3F));
                    result += static_cast<char>(0x80 | (code & 0x3F));
                }
                else
                {
                    result += static_cast<char>(0xF0 | code >> 18);
                    result += static_cast<char>(0x80 | (code >> 12 & 0x3F));
                    result += static_cast<char>(0x80 | (code >> 6 & 0x3F));
                    result += static_cast<char>(0x80 | (code & 0x3F));
                }
            }

            std::optional<u32> Hex(size_t at) const
            {
                u32 value = 0;

                if (at + 4 > text.size() || std::from_chars(text.data() + at, text.data() + at + 4, value, 16).ptr != text.data() + at + 4)
                {
                    return std::nullopt;
                }

                return value;
            }

            // The string whose opening quote is at the offset, with its escapes resolved.
            std::string String()
            {
                const size_t start = offset++;
                std::string result;

                for (;;)
                {
                    if (offset >= text.size())
                    {
                        throw Error("Unterminated string starting at", start);
                    }

                    const char character = text[offset];

                    if (character == '"')
                    {
                        ++offset;
                        return result;
                    }

                    if (static_cast<u8>(character) < 0x20)
                    {
                        throw Error("Invalid control character at", offset);
                    }

                    if (character != '\\')
                    {
                        result += character;
                        ++offset;
                        continue;
                    }

                    const char escape = offset + 1 < text.size() ? text[offset + 1] : '\0';
                    constexpr std::string_view Escapes = "\"\\/bfnrt";
                    constexpr std::string_view Values = "\"\\/\b\f\n\r\t";

                    if (const size_t found = Escapes.find(escape); found != std::string_view::npos && escape != '\0')
                    {
                        result += Values[found];
                        offset += 2;
                        continue;
                    }

                    std::optional<u32> code = escape == 'u' ? Hex(offset + 2) : std::nullopt;

                    if (!code)
                    {
                        throw Error(escape == 'u' ? "Invalid \\uXXXX escape" : "Invalid \\escape", offset);
                    }

                    offset += 6;

                    // A high surrogate followed by a low one is one character.
                    if (*code >= 0xD800 && *code < 0xDC00 && text.substr(offset).starts_with("\\u"))
                    {
                        if (const std::optional<u32> low = Hex(offset + 2); low && *low >= 0xDC00 && *low < 0xE000)
                        {
                            code = 0x10000 + ((*code - 0xD800) << 10) + (*low - 0xDC00);
                            offset += 6;
                        }
                    }

                    AppendUtf8(result, *code);
                }
            }

            std::string_view text;
            const std::filesystem::path& path;
            std::vector<size_t> line_starts;
        };
    }

    JsonDocument ParseJson(std::span<const u8> data, const std::filesystem::path& path)
    {
        std::string_view text(reinterpret_cast<const char*>(data.data()), data.size());

        if (text.starts_with("\xEF\xBB\xBF"))
        {
            text.remove_prefix(3);
        }

        JsonReader reader(text, path);
        JsonDocument document{ path, reader.Value() };

        if (reader.Skip() >= 0)
        {
            throw reader.Error("unexpected data after the document", reader.offset);
        }

        return document;
    }

    const JsonNode& GetMember(const JsonNode& node, std::string_view key, const std::filesystem::path& file)
    {
        const JsonNode* found = node.Find(key);

        if (found == nullptr)
        {
            throw Fail("CK2001", std::format("expected '{}' in the glTF", key), SourceLocation{ file });
        }

        return *found;
    }

    const JsonNode& GetItem(const JsonNode& node, i64 index, const std::filesystem::path& file)
    {
        if (node.type != JsonNode::Type::Array || index < 0 || static_cast<u64>(index) >= node.items.size())
        {
            throw Fail("CK2001", std::format("the glTF has no element {} where it is needed", index), SourceLocation{ file });
        }

        return node.items[static_cast<size_t>(index)];
    }

    i64 GetInteger(const JsonNode& node, std::string_view key, const std::filesystem::path& file)
    {
        const JsonNode& member = GetMember(node, key, file);

        if (member.type != JsonNode::Type::Integer)
        {
            throw Fail("CK2001", std::format("'{}' in the glTF is not an integer", key), SourceLocation{ file });
        }

        return member.integer;
    }

    double GetNumber(const JsonNode* node, double fallback)
    {
        return node != nullptr && node->IsNumber() ? node->AsNumber() : fallback;
    }

    Image DecodeImage(std::span<const u8> data)
    {
        int width = 0;
        int height = 0;
        int channels = 0;
        stbi_uc* pixels = stbi_load_from_memory(data.data(), static_cast<int>(data.size()), &width, &height, &channels, 4);

        if (pixels == nullptr)
        {
            throw Fail("CK2001", std::format("the image cannot be decoded: {}", stbi_failure_reason()));
        }

        Image image{ static_cast<u32>(width), static_cast<u32>(height) };
        image.pixels.assign(pixels, pixels + static_cast<size_t>(width) * height * 4);
        stbi_image_free(pixels);

        return image;
    }

    void BleedImage(Image& image)
    {
        constexpr u32 Passes = 32;
        const size_t count = static_cast<size_t>(image.width) * image.height;
        std::vector<u8> known(count);
        u8 lowest = 255;
        u8 highest = 0;

        for (size_t pixel = 0; pixel < count; ++pixel)
        {
            const u8 alpha = image.pixels[pixel * 4 + 3];
            lowest = Math::Min(lowest, alpha);
            highest = Math::Max(highest, alpha);
            known[pixel] = alpha > 0;
        }

        if (lowest != 0 || highest == 0)
        {
            return;
        }

        // Each pass gives the transparent pixels next to a filled one the mean of the filled
        // ones around them.
        for (u32 pass = 0; pass < Passes && std::ranges::find(known, u8(0)) != known.end(); ++pass)
        {
            const std::vector<u8> before = known;
            const std::vector<u8> colors = image.pixels;

            for (u32 y = 0; y < image.height; ++y)
            {
                for (u32 x = 0; x < image.width; ++x)
                {
                    const size_t pixel = static_cast<size_t>(y) * image.width + x;

                    if (before[pixel])
                    {
                        continue;
                    }

                    float total[3] = {};
                    float filled = 0.0f;

                    for (int dy = -1; dy <= 1; ++dy)
                    {
                        for (int dx = -1; dx <= 1; ++dx)
                        {
                            const i64 ny = static_cast<i64>(y) + dy;
                            const i64 nx = static_cast<i64>(x) + dx;

                            if ((dy == 0 && dx == 0) || ny < 0 || nx < 0 || ny >= image.height || nx >= image.width)
                            {
                                continue;
                            }

                            const size_t neighbor = static_cast<size_t>(ny) * image.width + static_cast<size_t>(nx);

                            for (u32 channel = 0; channel < 3; ++channel)
                            {
                                total[channel] += before[neighbor] ? static_cast<float>(colors[neighbor * 4 + channel]) : 0.0f;
                            }

                            filled += before[neighbor] ? 1.0f : 0.0f;
                        }
                    }

                    if (filled > 0.0f)
                    {
                        for (u32 channel = 0; channel < 3; ++channel)
                        {
                            image.pixels[pixel * 4 + channel] = static_cast<u8>(std::nearbyint(total[channel] / filled));
                        }

                        known[pixel] = 1;
                    }
                }
            }
        }

        // What no pass reached takes the mean of every filled pixel.
        double sum[3] = {};
        size_t filled = 0;

        for (size_t pixel = 0; pixel < count; ++pixel)
        {
            for (u32 channel = 0; channel < 3 && known[pixel]; ++channel)
            {
                sum[channel] += image.pixels[pixel * 4 + channel];
            }

            filled += known[pixel];
        }

        for (size_t pixel = 0; pixel < count && filled < count; ++pixel)
        {
            for (u32 channel = 0; channel < 3 && !known[pixel]; ++channel)
            {
                image.pixels[pixel * 4 + channel] = static_cast<u8>(std::nearbyint(sum[channel] / static_cast<double>(filled)));
            }
        }
    }

    Wav ReadWav(std::span<const u8> data)
    {
        const auto fail = [](std::string_view reason) { return Fail("CK2001", std::format("the sound is not a PCM WAV file: {}", reason)); };

        if (data.size() < 12 || std::memcmp(data.data(), "RIFF", 4) != 0)
        {
            throw fail("file does not start with RIFF id");
        }

        if (std::memcmp(data.data() + 8, "WAVE", 4) != 0)
        {
            throw fail("not a WAVE file");
        }

        Wav wav;
        u32 width = 0;

        for (size_t offset = 12; offset + 8 <= data.size();)
        {
            const u32 size = ReadU32(data, offset + 4);
            const size_t body = offset + 8;
            const std::span<const u8> chunk = data.subspan(body, Math::Min(static_cast<size_t>(size), data.size() - body));

            if (std::memcmp(data.data() + offset, "fmt ", 4) == 0)
            {
                if (chunk.size() < 16)
                {
                    throw fail("the fmt chunk is too short");
                }

                const u16 format = ReadU16(chunk, 0);
                const bool extensible_pcm = format == 0xFFFE && chunk.size() >= 26 && ReadU16(chunk, 24) == 1;

                if (format != 1 && !extensible_pcm)
                {
                    throw fail(std::format("unknown format: {}", format));
                }

                wav.channel_count = ReadU16(chunk, 2);
                wav.sample_rate = ReadU32(chunk, 4);
                width = (ReadU16(chunk, 14) + 7u) / 8u;

                if (wav.channel_count == 0 || width == 0)
                {
                    throw fail("bad number of channels or sample width");
                }
            }
            else if (std::memcmp(data.data() + offset, "data", 4) == 0)
            {
                if (width == 0)
                {
                    throw fail("data chunk before fmt chunk");
                }

                const size_t frame_size = static_cast<size_t>(width) * wav.channel_count;
                const size_t sample_count = chunk.size() / frame_size * wav.channel_count;
                wav.samples.resize(sample_count);

                // 8-bit samples are unsigned and wider ones signed, least significant byte
                // first, so the top two bytes of a wider sample are its 16-bit value.
                for (size_t sample = 0; sample < sample_count; ++sample)
                {
                    const u8* bytes = chunk.data() + sample * width;
                    wav.samples[sample] = width == 1 ? static_cast<i16>((bytes[0] - 128) * 256) : static_cast<i16>(bytes[width - 2] | bytes[width - 1] << 8);
                }

                return wav;
            }

            offset = body + size + (size & 1);
        }

        throw fail("fmt chunk and/or data chunk missing");
    }

    Schema ReadSchema(const std::filesystem::path& path)
    {
        std::vector<u8> data;

        if (!TryLoadFile(path, data))
        {
            throw Fail("CK2001", std::format("failed to read {}", path.string()), SourceLocation{ path });
        }

        Schema schema;
        ArchiveReader reader(data);
        reader >> schema;

        if (reader.IsError())
        {
            throw Fail("CK2001", std::format("{} is not a component schema", path.string()), SourceLocation{ path });
        }

        return schema;
    }

    Rules LoadRules(const std::filesystem::path& root, const std::set<std::string, std::less<>>& sections)
    {
        const std::filesystem::path path = root / "AssetRules.json";
        std::error_code error;

        if (!std::filesystem::is_regular_file(path, error))
        {
            return {};
        }

        Rules rules;
        auto document = std::make_shared<JsonDocument>(ParseJson(ReadSource(path), path));
        const JsonNode& top = document->root;

        const auto unknown = [](const std::string& key)
        {
            return key != "roots" && key != "rules";
        };

        if (top.type != JsonNode::Type::Object || std::ranges::any_of(top.keys, unknown))
        {
            throw document->Fail("CK2003", "the rules are an object of 'roots' and 'rules'", top);
        }

        if (const JsonNode* roots = top.Find("roots"); roots != nullptr)
        {
            for (const JsonNode& glob : roots->items)
            {
                if (glob.type != JsonNode::Type::String)
                {
                    throw document->Fail("CK2003", "a root is a glob", glob);
                }

                rules.roots.push_back(glob.string);
            }
        }

        if (const JsonNode* entries = top.Find("rules"); entries != nullptr)
        {
            for (const JsonNode& entry : entries->items)
            {
                const JsonNode* match = entry.Find("match");

                if (match == nullptr || match->type != JsonNode::Type::String)
                {
                    throw document->Fail("CK2003", "a rule is an object with a 'match' glob", entry);
                }

                for (size_t index = 0; index < entry.keys.size(); ++index)
                {
                    if (entry.keys[index] != "match" && (!sections.contains(entry.keys[index]) || entry.items[index].type != JsonNode::Type::Object))
                    {
                        throw document->Fail("CK2003", std::format("'{}' is not a settings section", entry.keys[index]), entry.items[index]);
                    }
                }

                rules.rules.push_back(&entry);
            }
        }

        rules.document = std::move(document);

        return rules;
    }

    static bool MatchSegment(std::string_view text, std::string_view pattern)
    {
        size_t star = std::string_view::npos;
        size_t resume = 0;
        size_t at = 0;

        for (size_t index = 0; index < text.size();)
        {
            if (at < pattern.size() && (pattern[at] == '?' || pattern[at] == text[index]))
            {
                ++at;
                ++index;
            }
            else if (at < pattern.size() && pattern[at] == '*')
            {
                star = at++;
                resume = index;
            }
            else if (star != std::string_view::npos)
            {
                at = star + 1;
                index = ++resume;
            }
            else
            {
                return false;
            }
        }

        while (at < pattern.size() && pattern[at] == '*')
        {
            ++at;
        }

        return at == pattern.size();
    }

    static std::vector<std::string_view> SplitPath(std::string_view path)
    {
        std::vector<std::string_view> segments;

        for (size_t start = 0; start <= path.size();)
        {
            const size_t end = Math::Min(path.find('/', start), path.size());
            segments.push_back(path.substr(start, end - start));
            start = end + 1;
        }

        return segments;
    }

    static bool MatchSegments(std::span<const std::string_view> path, std::span<const std::string_view> pattern)
    {
        if (pattern.empty())
        {
            return path.empty();
        }

        if (pattern[0] == "**")
        {
            for (size_t skipped = 0; skipped <= path.size(); ++skipped)
            {
                if (MatchSegments(path.subspan(skipped), pattern.subspan(1)))
                {
                    return true;
                }
            }

            return false;
        }

        return !path.empty() && MatchSegment(path[0], pattern[0]) && MatchSegments(path.subspan(1), pattern.subspan(1));
    }

    bool MatchGlob(std::string_view path, std::string_view pattern)
    {
        const std::vector<std::string_view> path_segments = SplitPath(path);
        const std::vector<std::string_view> pattern_segments = SplitPath(pattern);

        return MatchSegments(path_segments, pattern_segments);
    }

    // The settings the rules set for the path, the later rule winning, by key.
    static std::map<std::string, const JsonNode*> GetOverrides(const Rules& rules, std::string_view path, std::string_view section)
    {
        std::map<std::string, const JsonNode*> overrides;

        for (const JsonNode* rule : rules.rules)
        {
            const JsonNode* body = rule->Find(section);

            if (body != nullptr && MatchGlob(path, rule->Find("match")->string))
            {
                for (size_t index = 0; index < body->keys.size(); ++index)
                {
                    overrides[body->keys[index]] = &body->items[index];
                }
            }
        }

        return overrides;
    }

    void ResolveSettings(const Rules& rules, std::string_view path, std::string_view section, std::span<const SettingField> fields)
    {
        for (const auto& [key, node] : GetOverrides(rules, path, section))
        {
            const auto field = std::ranges::find(fields, key, &SettingField::name);

            if (field == fields.end())
            {
                throw rules.document->Fail("CK2003", std::format("'{}' is not a {} setting", key, section), *node);
            }

            const auto wrong = [&](std::string_view type) { return rules.document->Fail("CK2003", std::format("the {} setting '{}' is a {}", section, key, type), *node); };

            if (std::string* const* text = std::get_if<std::string*>(&field->value))
            {
                if (node->type != JsonNode::Type::String)
                {
                    throw wrong("string");
                }

                **text = node->string;
            }
            else if (bool* const* flag = std::get_if<bool*>(&field->value))
            {
                if (node->type != JsonNode::Type::Boolean)
                {
                    throw wrong("boolean");
                }

                **flag = node->boolean;
            }
            else if (std::vector<std::string>* const* list = std::get_if<std::vector<std::string>*>(&field->value))
            {
                const auto not_string = [](const JsonNode& item)
                {
                    return item.type != JsonNode::Type::String;
                };

                if (node->type != JsonNode::Type::Array || std::ranges::any_of(node->items, not_string))
                {
                    throw wrong("list of strings");
                }

                (*list)->clear();
                std::ranges::transform(node->items, std::back_inserter(**list), &JsonNode::string);
            }
        }
    }

    static void WriteCanonical(const JsonNode& node, std::string& text)
    {
        switch (node.type)
        {
        case JsonNode::Type::Null: text += "null"; break;
        case JsonNode::Type::Boolean: text += node.boolean ? "true" : "false"; break;
        case JsonNode::Type::Integer: text += std::to_string(node.integer); break;
        case JsonNode::Type::Number: text += std::format("{}", node.number); break;
        case JsonNode::Type::String: text += QuoteJson(node.string); break;
        case JsonNode::Type::Array:
            text += '[';

            for (size_t index = 0; index < node.items.size(); ++index)
            {
                text += index > 0 ? "," : "";
                WriteCanonical(node.items[index], text);
            }

            text += ']';
            break;
        case JsonNode::Type::Object:
        {
            std::map<std::string_view, const JsonNode*> members;

            for (size_t index = 0; index < node.keys.size(); ++index)
            {
                members[node.keys[index]] = &node.items[index];
            }

            text += '{';

            for (const auto& [key, value] : members)
            {
                text += text.back() == '{' ? "" : ",";
                text += QuoteJson(key) + ":";
                WriteCanonical(*value, text);
            }

            text += '}';
            break;
        }
        }
    }

    std::string FingerprintSettings(const Rules& rules, std::string_view path, std::string_view section)
    {
        std::string text = "{";

        for (const auto& [key, node] : GetOverrides(rules, path, section))
        {
            text += text.size() > 1 ? "," : "";
            text += QuoteJson(key) + ":";
            WriteCanonical(*node, text);
        }

        text += "}";

        return Digest({ reinterpret_cast<const u8*>(text.data()), text.size() });
    }

    std::optional<std::pair<Reason, std::string>> Explain(const CacheKey* old_key, const CacheKey& new_key)
    {
        if (old_key == nullptr)
        {
            return std::pair(Reason::New, std::string());
        }

        const auto changed_key = [](const std::map<std::string, std::string>& before, const std::map<std::string, std::string>& after)
        {
            std::set<std::string> keys;

            for (const auto* map : { &before, &after })
            {
                std::ranges::transform(*map, std::inserter(keys, keys.end()), [](const auto& entry)
                {
                    return entry.first;
                });
            }

            for (const std::string& key : keys)
            {
                const auto old_value = before.find(key);
                const auto new_value = after.find(key);

                if ((old_value == before.end()) != (new_value == after.end()) || (old_value != before.end() && old_value->second != new_value->second))
                {
                    return key;
                }
            }

            return std::string();
        };

        if (old_key->target != new_key.target) return std::pair(Reason::TargetChanged, std::string());
        if (old_key->compiler != new_key.compiler) return std::pair(Reason::CompilerChanged, std::string());
        if (old_key->formats != new_key.formats) return std::pair(Reason::FormatChanged, changed_key(old_key->formats, new_key.formats));
        if (old_key->tools != new_key.tools) return std::pair(Reason::ToolChanged, changed_key(old_key->tools, new_key.tools));
        if (old_key->settings != new_key.settings) return std::pair(Reason::SettingsChanged, std::string());
        if (old_key->source != new_key.source) return std::pair(Reason::SourceChanged, std::string());
        if (old_key->dependencies != new_key.dependencies) return std::pair(Reason::DependencyChanged, changed_key(old_key->dependencies, new_key.dependencies));

        return std::nullopt;
    }
}
