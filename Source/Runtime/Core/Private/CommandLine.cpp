#include <CommandLine.h>

#include <filesystem>
#include <string>
#include <vector>

static std::vector<std::string> s_arguments;

void CommandLine::Init(int argc, const char* const* argv)
{
    s_arguments.assign(argv, argv + argc);
}

std::filesystem::path CommandLine::GetProgramPath()
{
    if (s_arguments.empty())
    {
        return {};
    }

    return std::filesystem::absolute(s_arguments[0]);
}

bool CommandLine::HasArg(const char* name)
{
    // The first argument is the program name, not a flag.
    for (size_t index = 1; index < s_arguments.size(); ++index)
    {
        if (s_arguments[index] == name)
        {
            return true;
        }
    }

    return false;
}

std::string_view CommandLine::GetArgValue(const char* name)
{
    for (size_t index = 1; index + 1 < s_arguments.size(); ++index)
    {
        if (s_arguments[index] == name)
        {
            return s_arguments[index + 1];
        }
    }

    return {};
}
