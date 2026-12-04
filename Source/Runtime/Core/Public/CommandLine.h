#pragma once

#include <CoreTypes.h>

#include <filesystem>
#include <string_view>
#include <vector>

// Command line of the running program, so each module can read its own flags
// instead of main forwarding them.
namespace CommandLine
{
    // Keeps a copy of the arguments, so the caller's may go once it returns.
    CORE_API void Init(int argc, const char* const* argv);

    // Absolute path of the running executable, as the system reports it, or the first
    // argument made absolute where the system cannot tell.
    std::filesystem::path GetProgramPath();

    // True when name appears after the program name.
    CORE_API bool HasArg(const char* name);

    // The argument that follows name, or empty when name is absent or last.
    CORE_API std::string_view GetArgValue(const char* name);

    // The argument after each place name appears, for an option given more than once.
    std::vector<std::string_view> GetArgValues(const char* name);
}
