#pragma once

#include <deque>
#include <functional>
#include <span>
#include <unordered_map>
#include <vector>

#include <CoreTypes.h>

namespace RHI
{
    struct GPUBuffer;
}

// The bookkeeping of the work Graphics does across frames, without the GPU, so that it can be
// tested on its own. Graphics.h has the functions that use them.

// Releases that wait until no frame the GPU may still be drawing can read what they free. Each
// is added with the frame it was added in, and runs once that frame is done. The frames they are
// added with never go back, as the frames do not.
class DeferredReleaseQueue
{
public:
    using Release = std::move_only_function<void()>;

    void Add(u64 frame, Release release);

    // Runs the releases added in the frame or before it, oldest first. A release may add
    // another, which waits for a later frame of its own.
    void RunUntil(u64 frame);

    // Runs every release, as when the GPU is idle.
    void RunAll();

    size_t GetCount() const { return releases.size(); }

private:
    struct Entry
    {
        u64 frame;
        Release release;
    };

    std::deque<Entry> releases;
};

// Copies of bytes into GPU buffers that wait for a frame with room for them. The bytes are kept
// until then, so whatever they came from can change or go meanwhile.
//
// The copies into a buffer are taken in the order they were queued, so that a later copy into
// the same bytes wins. A copy can be cancelled until it is taken, which a caller has to do before
// it gives the bytes it was to write into to anything else.
class BufferUploadQueue
{
public:
    struct Upload
    {
        u64 id = 0;
        RHI::GPUBuffer* buffer = nullptr;
        u64 offset = 0;
        std::vector<u8> bytes;
    };

    // Queues the copy, and returns its id, which is never 0.
    u64 Queue(RHI::GPUBuffer* buffer, u64 offset, std::span<const u8> bytes);

    // Takes the copy out of the queue. False when it has been taken already, or cancelled.
    bool Cancel(u64 id);

    // Takes the oldest copies into the buffer while their bytes fit in the budget, which leaves
    // the rest, from the first that does not fit, for a later frame. Returns how many bytes it
    // took.
    u64 Take(RHI::GPUBuffer* buffer, u64 budget, std::vector<Upload>& taken);

    // Cancels every copy into the buffer, as when it goes.
    void CancelAll(RHI::GPUBuffer* buffer);

    // Makes every copy into the buffer a copy into the other one, at the same offset and with the
    // same id, as when a buffer is moved into a larger one. They keep their order among the copies
    // into the other one by their ids, which is the order they were queued in.
    void Move(RHI::GPUBuffer* from, RHI::GPUBuffer* to);

    void Clear();

    size_t GetCount() const { return owners.size(); }
    u64 GetQueuedBytes() const { return queued_bytes; }

private:
    std::unordered_map<RHI::GPUBuffer*, std::deque<Upload>> queues;

    // The buffer of each copy that waits, by its id.
    std::unordered_map<u64, RHI::GPUBuffer*> owners;

    u64 next_id = 1;
    u64 queued_bytes = 0;
};
