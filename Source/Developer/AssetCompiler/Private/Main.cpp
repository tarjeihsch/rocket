#include <algorithm>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

#include <AssetCompiler.h>
#include <CommandLine.h>

#include "AssetCompilerUtils.h"

static constexpr const char* Usage =
    "Usage: RocketAssetCompilationTool --mount NAME=PATH [--mount NAME=PATH ...] --output DIR --cache DIR\n"
    "                                  [--package FILE] [--target TARGET] [--schema FILE] [--jobs N] [--force] [--watch]\n"
    "\n"
    "Compiles every authored asset under the source roots it mounts into the cooked folder.\n"
    "\n"
    "  --mount    source root mounted as NAME=PATH, whose assets cook under NAME/, repeatable\n"
    "  --output   cooked root\n"
    "  --cache    cache and report directory\n"
    "  --package  package file the cooked root is packed into\n"
    "  --target   Windows-Vulkan-Development (the default) or Windows-Vulkan-Shipping\n"
    "  --schema   component schema the game exported, which levels are compiled against\n"
    "  --jobs     parallel compilations, one per hardware thread by default\n"
    "  --force    recompile everything\n"
    "  --watch    after compiling, recompile the sources that change until stopped\n";

static int Refuse(const std::string& message)
{
    std::fputs(std::format("{}rocket: error: {}\n", Usage, message).c_str(), stderr);
    return 2;
}

int main(int argc, char** argv)
{
    CommandLine::Init(argc, argv);

    if (CommandLine::HasArg("--help") || CommandLine::HasArg("-h"))
    {
        std::fputs(Usage, stdout);
        return 0;
    }

    // The tool is installed to <prefix>/bin, beside the external tools it runs.
    const std::filesystem::path prefix = CommandLine::GetProgramPath().parent_path().parent_path();
    AssetCompiler::CookSettings settings;
    settings.output = AssetCompiler::ToPath(CommandLine::GetArgValue("--output"));
    settings.cache = AssetCompiler::ToPath(CommandLine::GetArgValue("--cache"));
    settings.package = AssetCompiler::ToPath(CommandLine::GetArgValue("--package"));
    settings.schema = AssetCompiler::ToPath(CommandLine::GetArgValue("--schema"));
    settings.tools = prefix / "bin" / "ThirdParty";
    settings.shader_includes = prefix / "include" / "Graphics";
    settings.force = CommandLine::HasArg("--force");

    for (const std::string_view mount : CommandLine::GetArgValues("--mount"))
    {
        const size_t separator = mount.find('=');

        if (separator == 0 || separator == std::string_view::npos || separator + 1 == mount.size())
        {
            return Refuse(std::format("argument --mount: {} is not NAME=PATH", mount));
        }

        settings.mounts.push_back({ std::string(mount.substr(0, separator)), AssetCompiler::ToPath(mount.substr(separator + 1)) });
    }

    if (settings.mounts.empty() || settings.output.empty() || settings.cache.empty())
    {
        return Refuse("the arguments --mount, --output and --cache are required");
    }

    if (const std::string_view target = CommandLine::GetArgValue("--target"); !target.empty())
    {
        if (std::ranges::find(AssetCompiler::Targets, target, &AssetCompiler::Target::name) == std::end(AssetCompiler::Targets))
        {
            return Refuse(std::format("argument --target: invalid choice '{}'", target));
        }

        settings.target = target;
    }

    if (const std::string_view jobs = CommandLine::GetArgValue("--jobs"); !jobs.empty() && std::from_chars(jobs.data(), jobs.data() + jobs.size(), settings.jobs).ec != std::errc())
    {
        return Refuse(std::format("argument --jobs: invalid number '{}'", jobs));
    }

    try
    {
        for (size_t index = 0; index < settings.mounts.size(); ++index)
        {
            if (std::ranges::count(settings.mounts, settings.mounts[index].name, &AssetCompiler::Mount::name) > 1)
            {
                throw AssetCompiler::Fail("CK9001", "a mount name is given twice");
            }
        }

        if (CommandLine::HasArg("--watch"))
        {
            AssetCompiler::Watch(settings);
        }

        return AssetCompiler::Cook(settings).succeeded ? 0 : 1;
    }
    catch (const AssetCompiler::CompilationError& error)
    {
        for (const AssetCompiler::Diagnostic& diagnostic : error.diagnostics)
        {
            std::fputs(std::format("rocket: error {}: {}\n", diagnostic.code, diagnostic.message).c_str(), stderr);
        }

        return 1;
    }
}
