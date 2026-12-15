#include <CExec.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>
#include <Assertion.h>
#include <CommandLine.h>

namespace
{
    // A function-local static, so a command registered during static
    // initialization does not depend on this list being constructed first.
    std::vector<CExec*>& Registry()
    {
        static std::vector<CExec*> registry;

        return registry;
    }

    constexpr const char* kSeparators = " \t\r\n";

    // Takes the next whitespace-delimited word off the front of text.
    std::string_view TakeWord(std::string_view& text)
    {
        const size_t begin = text.find_first_not_of(kSeparators);

        if (begin == std::string_view::npos)
        {
            text = std::string_view();

            return std::string_view();
        }

        text.remove_prefix(begin);

        const size_t end = text.find_first_of(kSeparators);
        const std::string_view word = text.substr(0, end);

        text = end == std::string_view::npos ? std::string_view() : text.substr(end);

        return word;
    }
}

static void ExecListCommands(std::span<const std::string_view> arguments)
{
    Log::Printf(Log::Sinks::Console, "Available commands:");

    for (auto cmd : CExec::GetAll())
    {
        Log::Printf(Log::Sinks::Console, "%s", cmd->GetName());
    }
}
static CExec s_exec_list_commands("commands", ExecListCommands);

CExec::CExec(const char* name, CExecFunction function, CExecFlags flags)
    : name(name), function(function), flags(flags)
{
    // A name is what text resolves, so two commands cannot answer to it.
    ensure(Find(name) == nullptr);

    Registry().push_back(this);
}

CExec::~CExec()
{
    std::vector<CExec*>& registry = Registry();

    for (auto iterator = registry.begin(); iterator != registry.end(); ++iterator)
    {
        if (*iterator == this)
        {
            registry.erase(iterator);

            return;
        }
    }
}

CExec* CExec::Find(std::string_view name)
{
    for (CExec* command : Registry())
    {
        // Names ignore case, as CVarBase::Find does.
        const auto same_char = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };

        if (std::ranges::equal(name, std::string_view(command->GetName()), same_char))
        {
            return command;
        }
    }

    return nullptr;
}

bool CExec::Run(std::string_view line)
{
    const std::string_view name = TakeWord(line);

    if (name.empty())
    {
        return false;
    }

    if (CExec* command = Find(name))
    {
        // The words go to the command; nothing is copied on the way.
        std::vector<std::string_view> arguments;

        while (true)
        {
            const std::string_view argument = TakeWord(line);

            if (argument.empty())
            {
                break;
            }

            arguments.push_back(argument);
        }

        command->function(std::span<const std::string_view>(arguments));

        return true;
    }

    return false;
}

u32 CExec::RunCommandLine()
{
    u32 ran = 0;

    for (const std::string_view line : CommandLine::GetArgValues("-cexec"))
    {
        std::string_view rest = line;
        const std::string_view name = TakeWord(rest);
        const CExec* command = Find(name);

        if (command == nullptr)
        {
            Log::Warning("-cexec \"%.*s\": no such command", static_cast<int>(line.size()), line.data());
        }
        else if (!command->IsFlagSet(CExecFlags::CommandLine))
        {
            Log::Warning("-cexec \"%.*s\": %s may not be run from the command line", static_cast<int>(line.size()), line.data(), command->GetName());
        }
        else
        {
            Run(line);
            ++ran;
        }
    }

    return ran;
}

std::span<CExec* const> CExec::GetAll()
{
    const std::vector<CExec*>& registry = Registry();

    return std::span<CExec* const>(registry.data(), registry.size());
}