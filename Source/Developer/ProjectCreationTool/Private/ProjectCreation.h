#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace ProjectCreation
{
    // The templates under the folder, by name: each folder in it that is not hidden.
    std::map<std::string, std::filesystem::path> AvailableTemplates(const std::filesystem::path& templates);

    // Copies the template into the output folder, which must be empty or new, and replaces
    // {{Name}} with the name and {{RocketRoot}} with the Rocket root in every text file. Files
    // keep their bytes otherwise, so their line endings stay those of the template.
    bool CreateProject(const std::filesystem::path& output,
                       std::string_view name,
                       const std::filesystem::path& rocket_root,
                       const std::filesystem::path& templates,
                       std::string_view template_name,
                       std::string& error);
}
