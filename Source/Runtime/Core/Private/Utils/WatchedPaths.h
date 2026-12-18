#pragma once

#include <mutex>
#include <set>
#include <string>
#include <vector>

// The files a watcher's thread saw change or go, until the frame takes them. A path is in one
// set at a time: its latest event wins.
struct WatchedPaths
{
    void Add(const std::string& name, bool changed);

    std::vector<std::string> TakeChanges();
    std::vector<std::string> TakeRemovals();

private:
    std::mutex mutex;
    std::set<std::string> changes;
    std::set<std::string> removals;
};
