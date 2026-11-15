#include "Utils/DirectoryWatcher.h"

#include <functional>
#include <mutex>
#include <set>
#include <thread>

#include "Utils/Thread.h"

#if defined(_WIN32)

#include <Windows.h>

// The most changes the system holds for the thread between two of its reads. A burst
// past it is lost, which the debounce of the asset manager makes unlikely.
static constexpr DWORD BufferSize = 64 * 1024;

struct DirectoryWatcher::State
{
    HANDLE directory = INVALID_HANDLE_VALUE;

    // Signaled to end the thread.
    HANDLE stop = nullptr;

    std::thread thread;

    std::mutex mutex;
    std::set<std::string> changes;
    std::set<std::string> removals;
};

static void AddChanges(DirectoryWatcher::State& state, const std::vector<char>& received)
{
    const char* cursor = received.data();

    while (true)
    {
        const FILE_NOTIFY_INFORMATION& information = *reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(cursor);

        // A file that was written is reported by the write, one that is renamed into
        // place by the name it took, and a file that was deleted or renamed away is
        // reported as a removal. A path is in one set at a time: its latest event wins.
        const bool changed = information.Action == FILE_ACTION_ADDED || information.Action == FILE_ACTION_MODIFIED || information.Action == FILE_ACTION_RENAMED_NEW_NAME;
        const bool removed = information.Action == FILE_ACTION_REMOVED || information.Action == FILE_ACTION_RENAMED_OLD_NAME;

        if (changed || removed)
        {
            const std::filesystem::path path(std::wstring(information.FileName, information.FileNameLength / sizeof(WCHAR)));
            const std::u8string u8_name = path.generic_u8string();
            const std::string name(u8_name.begin(), u8_name.end());

            std::lock_guard lock(state.mutex);

            if (changed)
            {
                state.removals.erase(name);
                state.changes.insert(name);
            }
            else
            {
                state.changes.erase(name);
                state.removals.insert(name);
            }
        }

        if (information.NextEntryOffset == 0)
        {
            return;
        }

        cursor += information.NextEntryOffset;
    }
}

static void Watch(DirectoryWatcher::State& state)
{
    SetCurrentThreadName("DirectoryWatcher");

    std::vector<char> buffer(BufferSize);

    OVERLAPPED overlapped = {};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    const HANDLE events[] = { overlapped.hEvent, state.stop };

    const auto read = [&]
    {
        return ReadDirectoryChangesW(state.directory, buffer.data(), BufferSize, TRUE,
            FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE,
            nullptr, &overlapped, nullptr);
    };

    bool reading = read();

    while (reading)
    {
        if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0)
        {
            // The read is still pending, and has to end before its buffer goes.
            CancelIoEx(state.directory, &overlapped);

            DWORD ignored = 0;
            GetOverlappedResult(state.directory, &overlapped, &ignored, TRUE);
            break;
        }

        DWORD size = 0;
        reading = GetOverlappedResult(state.directory, &overlapped, &size, FALSE);
        ResetEvent(overlapped.hEvent);

        // The next read is started before the changes are taken apart, so the changes
        // that happen meanwhile are held for it. A read of nothing is the buffer
        // overflowing, which has no changes to take.
        std::vector<char> received(buffer.begin(), buffer.begin() + size);

        reading = reading && read();

        if (size != 0)
        {
            AddChanges(state, received);
        }
    }

    CloseHandle(overlapped.hEvent);
}

DirectoryWatcher::DirectoryWatcher(const std::filesystem::path& directory)
    : state(std::make_unique<State>())
{
    state->directory = CreateFileW(directory.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    state->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);

    state->thread = std::thread(Watch, std::ref(*state));
}

DirectoryWatcher::~DirectoryWatcher()
{
    SetEvent(state->stop);
    state->thread.join();

    CloseHandle(state->stop);
    CloseHandle(state->directory);
}

std::vector<std::string> DirectoryWatcher::TakeChanges()
{
    std::lock_guard lock(state->mutex);

    std::vector<std::string> changes(state->changes.begin(), state->changes.end());
    state->changes.clear();

    return changes;
}

std::vector<std::string> DirectoryWatcher::TakeRemovals()
{
    std::lock_guard lock(state->mutex);

    std::vector<std::string> removals(state->removals.begin(), state->removals.end());
    state->removals.clear();

    return removals;
}

#else

struct DirectoryWatcher::State
{
};

DirectoryWatcher::DirectoryWatcher(const std::filesystem::path& directory)
{
}

DirectoryWatcher::~DirectoryWatcher() = default;

std::vector<std::string> DirectoryWatcher::TakeChanges()
{
    return {};
}

std::vector<std::string> DirectoryWatcher::TakeRemovals()
{
    return {};
}

#endif
