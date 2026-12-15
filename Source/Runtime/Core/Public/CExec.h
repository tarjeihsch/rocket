#pragma once

#include <CoreTypes.h>

#include <span>
#include <string_view>

// A command run by name from text: "spawn_vehicle 0 2 -8". The arguments are
// views into the caller's line, so a command never copies or owns them.
using CExecFunction = void (*)(std::span<const std::string_view> arguments);

enum class CExecFlags : u8
{
    None = 0,

    // May be run from the process command line at startup (-cexec). A command
    // without this flag is only reachable where a caller asks for it by name.
    CommandLine = 1 << 0
};

/**
 * A named command. It carries the name text resolves, the function that runs and
 * how it may be reached, and nothing else: what a command does belongs to the
 * module that registers it.
 */
class CExec
{
public:
    CExec(const char* name, CExecFunction function, CExecFlags flags = CExecFlags::None);
    ~CExec();

    CExec(const CExec&) = delete;
    CExec& operator=(const CExec&) = delete;

    const char* GetName() const { return name; }
    CExecFlags GetFlags() const { return flags; }

    bool IsFlagSet(CExecFlags flag) const
    {
        return (static_cast<u8>(flags) & static_cast<u8>(flag)) != 0;
    }

    static CExec* Find(std::string_view name);

    // Runs one line as a command: the first word names it, the rest are its
    // arguments. False when the name is not a command. Setting a variable is a
    // separate call on CVar, not something a command does on the way through.
    static bool Run(std::string_view line);

    // Runs each -cexec "<line>" of the process command line, in order, whose command
    // has CExecFlags::CommandLine, and warns of the others. A main calls it once its
    // modules are registered. Returns how many ran.
    static u32 RunCommandLine();

    static std::span<CExec* const> GetAll();

private:
    const char* name;
    CExecFunction function;
    CExecFlags flags;
};