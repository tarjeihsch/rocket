#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// Reports the files that change under a directory. A thread of its own waits on the
// operating system and collects the paths, so watching costs a frame nothing until it
// asks for them. Only Windows is implemented, and elsewhere nothing is ever reported.
class DirectoryWatcher
{
public:
    // What the thread of the watcher works on.
    struct State;

    // Starts watching the directory and the folders under it.
    explicit DirectoryWatcher(const std::filesystem::path& directory);
    ~DirectoryWatcher();

    DirectoryWatcher(const DirectoryWatcher&) = delete;
    DirectoryWatcher& operator=(const DirectoryWatcher&) = delete;

    // The files that were created, written or renamed into place since the last call,
    // as paths under the directory with forward slashes. A file that changed more than
    // once is reported once.
    std::vector<std::string> TakeChanges();
    std::vector<std::string> TakeRemovals();

private:
    std::unique_ptr<State> state;
};
