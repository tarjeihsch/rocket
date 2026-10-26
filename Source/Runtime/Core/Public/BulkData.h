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

// Reads ranges of the bulk section of one cooked asset into memory the caller
// owns. A read runs on a worker and resumes the caller on the main thread.
struct BulkReader
{
    // The cooked file, which names the asset in the log as well.
    const std::string& path;

    // Where the bulk section starts in the file.
    u64 section_offset;

    Task<void> Read(BulkData range, void* destination) const;
};
