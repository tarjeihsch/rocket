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
    std::string channel_variable;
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

    void ReadOutput(std::string& output);
    void ReadChannel(std::vector<u8>& bytes);

private:
    struct State;
    std::unique_ptr<State> state;
};
