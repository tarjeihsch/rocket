#pragma once

#include <string>

#include <CoreTypes.h>
#include <Jobs/Task.h>

// A range of the bulk section a cooked asset ends with, counted from the start of
// the section. The section holds the bytes that load straight into the memory of
// what uses them, such as the texels of a bitmap into the upload ring, and the
// payload refers to them by their range instead of holding them.
struct BulkData
{
    u64 offset = 0;
    u64 size = 0;
};

// Where the bytes of one cooked asset come from, counted from the start of its
// file. A read runs on any thread, and returns whether it filled the destination.
class IBulkSource
{
public:
    virtual ~IBulkSource() = default;

    virtual bool Read(u64 offset, void* destination, u64 size) const = 0;
};

// Reads ranges of the bulk section of one cooked asset into memory the caller
// owns. A read runs on a worker and resumes the caller on the main thread. The
// reader stays valid while its asset is loaded, so a type that streams its bulk
// data keeps a copy and reads on with it after the load.
struct BulkReader
{
    // The name of the asset in the log.
    const std::string& path;

    // Where the bulk section starts in the file.
    u64 section_offset;

    const IBulkSource& source;

    Task<void> Read(BulkData range, void* destination) const;
};
