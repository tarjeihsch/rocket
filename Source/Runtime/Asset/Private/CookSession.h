#pragma once

#include <deque>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#include <CoreTypes.h>
#include <Utils/Process.h>

#include "CookProtocol.h"

class CookSession
{
public:
    static std::unique_ptr<CookSession> Start(const std::filesystem::path& settings_path);

    void Tick();
    u32 GetFailureCount() const;

private:
    explicit CookSession(const ProcessDesc& desc);

    void Handle(const CookEvent& event);
    void ForwardOutput();

    Process process;
    std::vector<u8> events;
    std::string pending_output;
    std::deque<std::string> recent_lines;
    std::unordered_set<std::string> failing;
    bool exit_reported = false;
};
