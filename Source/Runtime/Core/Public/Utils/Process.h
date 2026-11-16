#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <CoreTypes.h>

struct ProcessDesc
{
    std::filesystem::path executable;
    std::vector<std::string> arguments;
    std::vector<std::pair<std::string, std::string>> environment;
};

class Process
{
public:
    explicit Process(const ProcessDesc& desc);
    ~Process();

    Process(const Process&) = delete;
    Process& operator=(const Process&) = delete;

    bool IsRunning() const;
    i32 GetExitCode() const;

    // Appends what the process wrote to its stdout and stderr since the last call, without
    // waiting for more.
    void ReadOutput(std::string& output);

    struct State;

private:
    std::unique_ptr<State> state;
};
