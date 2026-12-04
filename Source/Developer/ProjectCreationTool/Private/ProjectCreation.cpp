#include "ProjectCreation.h"

#include <algorithm>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

#include <CoreTypes.h>
#include <Utils/File.h>

// A name starts with a letter and has only letters, digits and underscores, so it can name
// the CMake project and the targets in it.
static bool IsProjectName(std::string_view name)
{
    const auto is_ascii_letter = [](char character) { return (character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z'); };
    const auto is_name_character = [&](char character) { return is_ascii_letter(character) || (character >= '0' && character <= '9') || character == '_'; };

    return !name.empty() && is_ascii_letter(name.front()) && std::ranges::all_of(name, is_name_character);
}

// A file with a zero byte is binary, and is copied as it is.
static bool IsText(std::span<const u8> data)
{
    return std::ranges::find(data, u8(0)) == data.end();
}

static void ReplaceAll(std::vector<u8>& data, std::string_view token, std::string_view value)
{
    std::vector<u8> result;
    result.reserve(data.size());

    auto position = data.begin();

    for (;;)
    {
        const auto found = std::search(position, data.end(), token.begin(), token.end());
        result.insert(result.end(), position, found);

        if (found == data.end())
        {
            break;
        }

        result.insert(result.end(), value.begin(), value.end());
        position = found + static_cast<std::ptrdiff_t>(token.size());
    }

    data = std::move(result);
}

std::map<std::string, std::filesystem::path> ProjectCreation::AvailableTemplates(const std::filesystem::path& templates)
{
    std::map<std::string, std::filesystem::path> result;
    std::error_code error;

    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(templates, error))
    {
        const std::string name = entry.path().filename().string();

        if (entry.is_directory(error) && !name.starts_with('.'))
        {
            result.emplace(name, entry.path());
        }
    }

    return result;
}

bool ProjectCreation::CreateProject(const std::filesystem::path& output,
                                    std::string_view name,
                                    const std::filesystem::path& prefix,
                                    const std::filesystem::path& templates,
                                    std::string_view template_name,
                                    std::string& error)
{
    if (!IsProjectName(name))
    {
        error = "'" + std::string(name) + "' is not a project name, which starts with a letter and has only letters, digits and underscores";
        return false;
    }

    std::error_code code;

    if (std::filesystem::exists(output, code) && !std::filesystem::is_empty(output, code))
    {
        error = output.string() + " is not empty";
        return false;
    }

    const std::map<std::string, std::filesystem::path> available = AvailableTemplates(templates);

    if (available.empty())
    {
        error = "no project templates found in " + templates.string();
        return false;
    }

    const auto found = available.find(std::string(template_name));

    if (found == available.end())
    {
        error = "unknown template '" + std::string(template_name) + "', available templates:";

        for (const auto& [available_name, path] : available)
        {
            error += " " + available_name;
        }

        return false;
    }

    const std::filesystem::path& source_root = found->second;
    const std::string rocket_prefix = prefix.generic_string();
    std::error_code iteration;

    for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator(source_root, iteration))
    {
        if (!entry.is_regular_file(code))
        {
            continue;
        }

        std::vector<u8> data;

        if (!TryLoadFile(entry.path(), data))
        {
            error = "could not read " + entry.path().string();
            return false;
        }

        if (IsText(data))
        {
            ReplaceAll(data, "{{Name}}", name);
            ReplaceAll(data, "{{RocketPrefix}}", rocket_prefix);
        }

        const std::filesystem::path target = output / std::filesystem::relative(entry.path(), source_root);

        if (SaveFileAtomic(target, data) == SaveResult::Failed)
        {
            error = "could not write " + target.string();
            return false;
        }
    }

    if (iteration)
    {
        error = "could not read " + source_root.string() + ": " + iteration.message();
        return false;
    }

    return true;
}
