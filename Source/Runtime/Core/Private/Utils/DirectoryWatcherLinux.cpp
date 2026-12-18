#if RK_PLATFORM_LINUX

#include "Utils/DirectoryWatcher.h"

#include <cerrno>
#include <cstring>
#include <functional>
#include <map>
#include <string_view>
#include <thread>

#include "Utils/Thread.h"
#include "WatchedPaths.h"

#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <unistd.h>

// The most changes the system holds for the thread between two of its reads. A burst
// past it is lost, which the debounce of the asset manager makes unlikely.
static constexpr size_t BufferSize = 64 * 1024;

static constexpr uint32_t WatchEvents = IN_CREATE | IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE | IN_ONLYDIR | IN_DONT_FOLLOW | IN_EXCL_UNLINK;

struct DirectoryWatcher::State
{
    std::filesystem::path directory;
    int inotify = -1;

    // Written to end the thread.
    int stop = -1;

    // The folder each watch is on, under the directory, with forward slashes. Only the thread
    // touches it once it runs.
    std::map<int, std::string> folders;

    std::thread thread;
    WatchedPaths paths;
};

static std::string Join(const std::string& folder, std::string_view name)
{
    return folder.empty() ? std::string(name) : folder + '/' + std::string(name);
}

// Watches the folder and the folders under it. A folder that appears while the directory is
// watched can hold files before it has a watch, so they are reported then.
static void AddWatches(DirectoryWatcher::State& state, const std::string& folder, bool report)
{
    const std::filesystem::path path = folder.empty() ? state.directory : state.directory / folder;
    const int watch = inotify_add_watch(state.inotify, path.c_str(), WatchEvents);

    if (watch < 0)
    {
        return;
    }

    state.folders[watch] = folder;

    std::error_code error;

    for (std::filesystem::directory_iterator entry(path, error), end; !error && entry != end; entry.increment(error))
    {
        std::error_code entry_error;
        const std::string name = Join(folder, entry->path().filename().string());

        if (entry->is_symlink(entry_error) || entry_error)
        {
            continue;
        }

        if (entry->is_directory(entry_error))
        {
            AddWatches(state, name, report);
        }
        else if (report && entry->is_regular_file(entry_error))
        {
            state.paths.Add(name, true);
        }
    }
}

// The watches end with their folder moved away, and IN_IGNORED takes them out of the map.
static void RemoveWatches(DirectoryWatcher::State& state, const std::string& folder)
{
    const std::string prefix = folder + '/';

    for (const auto& [watch, name] : state.folders)
    {
        if (name == folder || name.starts_with(prefix))
        {
            inotify_rm_watch(state.inotify, watch);
        }
    }
}

// A file written or moved into place is a change, and one deleted or moved away a removal,
// as on Windows.
static void AddEvent(DirectoryWatcher::State& state, const inotify_event& event, const char* event_name)
{
    if ((event.mask & IN_IGNORED) != 0)
    {
        state.folders.erase(event.wd);
        return;
    }

    const auto folder = state.folders.find(event.wd);

    if (folder == state.folders.end() || event.len == 0)
    {
        return;
    }

    const std::string name = Join(folder->second, event_name);

    if ((event.mask & IN_ISDIR) != 0)
    {
        if ((event.mask & (IN_CREATE | IN_MOVED_TO)) != 0)
        {
            AddWatches(state, name, true);
        }
        else if ((event.mask & IN_MOVED_FROM) != 0)
        {
            RemoveWatches(state, name);
            state.paths.Add(name, false);
        }

        return;
    }

    if ((event.mask & (IN_CREATE | IN_CLOSE_WRITE | IN_MOVED_TO)) != 0)
    {
        state.paths.Add(name, true);
    }
    else if ((event.mask & (IN_DELETE | IN_MOVED_FROM)) != 0)
    {
        state.paths.Add(name, false);
    }
}

static void Watch(DirectoryWatcher::State& state)
{
    SetCurrentThreadName("DirectoryWatcher");

    alignas(inotify_event) char buffer[BufferSize];
    pollfd events[] = { { state.inotify, POLLIN, 0 }, { state.stop, POLLIN, 0 } };

    for (;;)
    {
        if (poll(events, 2, -1) < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }

            return;
        }

        if (events[1].revents != 0 || (events[0].revents & POLLIN) == 0)
        {
            return;
        }

        // A burst past the buffer is lost, as on Windows: IN_Q_OVERFLOW has no path to take.
        for (ssize_t size = 0; (size = read(state.inotify, buffer, sizeof(buffer))) > 0;)
        {
            for (ssize_t offset = 0; offset < size;)
            {
                inotify_event event = {};
                std::memcpy(&event, buffer + offset, sizeof(event));
                const char* event_name = buffer + offset + sizeof(event);
                offset += static_cast<ssize_t>(sizeof(event) + event.len);

                AddEvent(state, event, event_name);
            }
        }
    }
}

DirectoryWatcher::DirectoryWatcher(const std::filesystem::path& directory)
    : state(std::make_unique<State>())
{
    state->directory = directory;
    state->inotify = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    state->stop = eventfd(0, EFD_CLOEXEC);

    if (state->inotify >= 0 && state->stop >= 0)
    {
        AddWatches(*state, "", false);
        state->thread = std::thread(Watch, std::ref(*state));
    }
}

DirectoryWatcher::~DirectoryWatcher()
{
    if (state->thread.joinable())
    {
        const uint64_t signal = 1;

        while (write(state->stop, &signal, sizeof(signal)) < 0 && errno == EINTR)
        {
        }

        state->thread.join();
    }

    for (const int descriptor : { state->stop, state->inotify })
    {
        if (descriptor >= 0)
        {
            close(descriptor);
        }
    }
}

std::vector<std::string> DirectoryWatcher::TakeChanges()
{
    return state->paths.TakeChanges();
}

std::vector<std::string> DirectoryWatcher::TakeRemovals()
{
    return state->paths.TakeRemovals();
}

#endif
