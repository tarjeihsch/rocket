#include <filesystem>
#include <iostream>
#include <map>
#include <string>
#include <system_error>

#include <CommandLine.h>
#include <Log.h>

#include "ProjectCreation.h"

static constexpr const char* Usage =
    "Usage: ProjectCreationTool [--template <template>] [--name <name>] [--output <folder>]\n"
    "\n"
    "Creates a game project from a Rocket template: a Main program, a Game library and an\n"
    "Assets folder. Each option left out is asked for.\n"
    "\n"
    "  --template  project template\n"
    "  --name      project name, which starts with a letter and has only letters, digits and underscores\n"
    "  --output    empty or new folder the project is created in\n";

// The value of the option, or the answer to the prompt when the option is left out.
static std::string ArgOrAsk(const char* option, const std::string& prompt)
{
    std::string value(CommandLine::GetArgValue(option));

    if (value.empty())
    {
        Log::Printf("%s", prompt.c_str());
        std::getline(std::cin, value);
    }

    return value;
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    // The tool is installed to <prefix>/bin.
    const std::filesystem::path prefix = CommandLine::GetProgramPath().parent_path().parent_path();
    const std::filesystem::path templates = prefix / "Templates";
    const std::map<std::string, std::filesystem::path> available = ProjectCreation::AvailableTemplates(templates);

    if (CommandLine::HasArg("--help") || CommandLine::HasArg("-h"))
    {
        Log::Printf("%s\nTemplates:", Usage);

        for (const auto& [name, path] : available)
        {
            Log::Printf(" %s", name.c_str());
        }

        Log::Printf("\n");
        return 0;
    }

    std::error_code code;

    if (!std::filesystem::is_regular_file(prefix / "cmake" / "RocketConfig.cmake", code))
    {
        Log::Error("error: %s is not an installed Rocket, which the project builds against\n", prefix.string().c_str());
        return 1;
    }

    if (available.empty())
    {
        Log::Error("error: no project templates found in %s\n", templates.string().c_str());
        return 1;
    }

    std::string choices;

    for (const auto& [name, path] : available)
    {
        choices += choices.empty() ? name : ", " + name;
    }

    const std::string template_name = ArgOrAsk("--template", "Template (" + choices + "): ");
    const std::string name = ArgOrAsk("--name", "Project name: ");
    const std::filesystem::path output = ArgOrAsk("--output", "Output folder: ");

    std::string error;

    if (!ProjectCreation::CreateProject(output, name, prefix, templates, template_name, error))
    {
        Log::Error("error: %s\n", error.c_str());
        return 1;
    }

    Log::Printf("Created %s from %s in %s\n", name.c_str(), template_name.c_str(), std::filesystem::absolute(output, code).string().c_str());
    return 0;
}
