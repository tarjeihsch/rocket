#include "FrameQueues.h"

#include <algorithm>
#include <iterator>

#include <Assertion.h>

void DeferredReleaseQueue::Add(u64 frame, Release release)
{
    // The releases are run from the front, so a frame earlier than the last would wait behind it.
    ensure(releases.empty() || frame >= releases.back().frame, "A deferred release in frame %llu after one in frame %llu",
        static_cast<unsigned long long>(frame), static_cast<unsigned long long>(releases.back().frame));

    releases.push_back({ frame, std::move(release) });
}

void DeferredReleaseQueue::RunUntil(u64 frame)
{
    // Each is taken out before it runs, so one that adds another leaves the queue whole.
    while (!releases.empty() && releases.front().frame <= frame)
    {
        Release release = std::move(releases.front().release);
        releases.pop_front();
        release();
    }
}

void DeferredReleaseQueue::RunAll()
{
    while (!releases.empty())
    {
        Release release = std::move(releases.front().release);
        releases.pop_front();
        release();
    }
}

u64 BufferUploadQueue::Queue(RHI::GPUBuffer* buffer, u64 offset, std::span<const u8> bytes)
{
    const u64 id = next_id++;

    Upload upload;
    upload.id = id;
    upload.buffer = buffer;
    upload.offset = offset;
    upload.bytes.assign(bytes.begin(), bytes.end());

    queued_bytes += upload.bytes.size();
    queues[buffer].push_back(std::move(upload));
    owners.emplace(id, buffer);
    return id;
}

bool BufferUploadQueue::Cancel(u64 id)
{
    const auto owner = owners.find(id);

    if (owner == owners.end())
    {
        return false;
    }

    // The copies of a buffer are in the order of their ids.
    std::deque<Upload>& queue = queues[owner->second];
    const auto upload = std::lower_bound(queue.begin(), queue.end(), id, [](const Upload& entry, u64 value)
    {
        return entry.id < value;
    });

    queued_bytes -= upload->bytes.size();
    queue.erase(upload);

    if (queue.empty())
    {
        queues.erase(owner->second);
    }

    owners.erase(owner);
    return true;
}

u64 BufferUploadQueue::Take(RHI::GPUBuffer* buffer, u64 budget, std::vector<Upload>& taken)
{
    const auto entry = queues.find(buffer);

    if (entry == queues.end())
    {
        return 0;
    }

    std::deque<Upload>& queue = entry->second;
    u64 size = 0;

    while (!queue.empty() && size + queue.front().bytes.size() <= budget)
    {
        size += queue.front().bytes.size();
        owners.erase(queue.front().id);
        taken.push_back(std::move(queue.front()));
        queue.pop_front();
    }

    queued_bytes -= size;

    if (queue.empty())
    {
        queues.erase(entry);
    }

    return size;
}

void BufferUploadQueue::CancelAll(RHI::GPUBuffer* buffer)
{
    const auto entry = queues.find(buffer);

    if (entry == queues.end())
    {
        return;
    }

    for (const Upload& upload : entry->second)
    {
        queued_bytes -= upload.bytes.size();
        owners.erase(upload.id);
    }

    queues.erase(entry);
}

void BufferUploadQueue::Move(RHI::GPUBuffer* from, RHI::GPUBuffer* to)
{
    const auto entry = queues.find(from);

    if (from == to || entry == queues.end())
    {
        return;
    }

    std::deque<Upload> moved = std::move(entry->second);
    queues.erase(entry);

    for (Upload& upload : moved)
    {
        upload.buffer = to;
        owners[upload.id] = to;
    }

    std::deque<Upload>& queue = queues[to];
    std::deque<Upload> merged;

    std::merge(std::make_move_iterator(queue.begin()), std::make_move_iterator(queue.end()),
        std::make_move_iterator(moved.begin()), std::make_move_iterator(moved.end()),
        std::back_inserter(merged), [](const Upload& a, const Upload& b)
    {
        return a.id < b.id;
    });

    queue = std::move(merged);
}

void BufferUploadQueue::Clear()
{
    queues.clear();
    owners.clear();
    queued_bytes = 0;
}
