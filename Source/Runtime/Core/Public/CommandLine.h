#pragma once

#include <filesystem>

// Command line of the running program, so each module can read its own flags
// instead of main forwarding them.
namespace CommandLine
{
    void Init(int argc, char** argv);

    // Absolute path of the running executable when the launcher supplied one.
    std::filesystem::path GetProgramPath();

    // True when name appears after the program name.
    bool HasArg(const char* name);
}
