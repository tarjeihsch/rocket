#pragma once

#include <CoreTypes.h>

#include <filesystem>
#include <string_view>

// Command line of the running program, so each module can read its own flags
// instead of main forwarding them.
namespace CommandLine
{
    // Keeps a copy of the arguments, so the caller's may go once it returns.
    CORE_API void Init(int argc, const char* const* argv);

    // Absolute path of the running executable when the launcher supplied one.
    std::filesystem::path GetProgramPath();

    // True when name appears after the program name.
    CORE_API bool HasArg(const char* name);

    // The argument that follows name, or empty when name is absent or last.
    CORE_API std::string_view GetArgValue(const char* name);
}
