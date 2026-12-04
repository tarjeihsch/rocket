#include <CommandLine.h>

#include <filesystem>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <Windows.h>
#elif defined(__linux__)
#include <system_error>
#endif

static std::vector<std::string> s_arguments;

void CommandLine::Init(int argc, const char* const* argv)
{
    s_arguments.assign(argv, argv + argc);
}

// The path the system started the program from, which argv[0] is not when the program was
// found on PATH or started through a link.
static std::filesystem::path GetExecutablePath()
{
#if defined(_WIN32)
    std::wstring path(MAX_PATH, L'\0');

    for (;;)
    {
        const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));

        if (length == 0)
        {
            return {};
        }

        if (length < path.size())
        {
            path.resize(length);
            return path;
        }

        path.resize(path.size() * 2);
    }
#elif defined(__linux__)
    std::error_code error;
    std::filesystem::path path = std::filesystem::read_symlink("/proc/self/exe", error);

    return error ? std::filesystem::path() : path;
#else
    return {};
#endif
}

std::filesystem::path CommandLine::GetProgramPath()
{
    std::filesystem::path path = GetExecutablePath();

    if (!path.empty())
    {
        return path;
    }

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
    const std::vector<std::string_view> values = GetArgValues(name);

    return values.empty() ? std::string_view() : values.front();
}

std::vector<std::string_view> CommandLine::GetArgValues(const char* name)
{
    std::vector<std::string_view> values;

    for (size_t index = 1; index + 1 < s_arguments.size(); ++index)
    {
        if (s_arguments[index] == name)
        {
            values.push_back(s_arguments[index + 1]);
        }
    }

    return values;
}
