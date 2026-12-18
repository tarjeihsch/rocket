#include "WatchedPaths.h"

void WatchedPaths::Add(const std::string& name, bool changed)
{
    std::lock_guard lock(mutex);

    if (changed)
    {
        removals.erase(name);
        changes.insert(name);
    }
    else
    {
        changes.erase(name);
        removals.insert(name);
    }
}

std::vector<std::string> WatchedPaths::TakeChanges()
{
    std::lock_guard lock(mutex);

    std::vector<std::string> taken(changes.begin(), changes.end());
    changes.clear();

    return taken;
}

std::vector<std::string> WatchedPaths::TakeRemovals()
{
    std::lock_guard lock(mutex);

    std::vector<std::string> taken(removals.begin(), removals.end());
    removals.clear();

    return taken;
}
