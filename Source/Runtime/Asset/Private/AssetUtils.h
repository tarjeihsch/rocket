#pragma once

#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_set>

#include <CoreTypes.h>
#include <Utils/Process.h>

// Runs the asset compiler in watch mode beside a development build, which recompiles a
// source under Assets/ when it is saved. The compiler writes one line per compiled source
// and one per diagnostic, in the form MSVC prints its errors, and the session shows the
// diagnostics and the sources that failed or recovered in the console.
class AssetCompilerSession
{
public:
    // Reads the settings CMake writes beside the executable, one per line: the Python
    // executable, the package directory, the source, output and cache directories, the
    // target, the schema, and any plugin directories. Returns null without that file.
    static std::unique_ptr<AssetCompilerSession> Start(const std::filesystem::path& settings_path);

    explicit AssetCompilerSession(const ProcessDesc& desc);

    void Tick();
    u32 GetFailureCount() const;

private:
    void Handle(const std::string& line);

    Process process;
    std::string output;
    std::deque<std::string> recent_lines;
    std::unordered_set<std::string> failing;
    bool exit_reported = false;
};
