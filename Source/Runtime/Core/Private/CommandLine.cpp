#include <CommandLine.h>

#include <cstring>
#include <filesystem>

static int s_argc = 0;
static char** s_argv = nullptr;

void CommandLine::Init(int argc, char** argv)
{
    s_argc = argc;
    s_argv = argv;
}

std::filesystem::path CommandLine::GetProgramPath()
{
    if (s_argc <= 0 || s_argv == nullptr)
    {
        return {};
    }

    return std::filesystem::absolute(s_argv[0]);
}

bool CommandLine::HasArg(const char* name)
{
    // The first argument is the program name, not a flag.
    for (int index = 1; index < s_argc; ++index)
    {
        if (std::strcmp(s_argv[index], name) == 0)
        {
            return true;
        }
    }

    return false;
}

std::string_view CommandLine::GetArgValue(const char* name)
{
    for (int index = 1; index + 1 < s_argc; ++index)
    {
        if (std::strcmp(s_argv[index], name) == 0)
        {
            return s_argv[index + 1];
        }
    }

    return {};
}
