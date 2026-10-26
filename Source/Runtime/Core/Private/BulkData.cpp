#include <BulkData.h>

#include <cstdio>

#include <Assertion.h>

Task<void> BulkReader::Read(BulkData range, void* destination) const
{
    co_await JobHop(JobLane::Worker);

    // One fread of the whole range reads it from the file straight into the
    // destination. A stream would copy it through a small buffer of its own.
    std::FILE* file = std::fopen(path.c_str(), "rb");
    ensure(file != nullptr, "Failed to open %s", path.c_str());

    std::fseek(file, static_cast<long>(section_offset + range.offset), SEEK_SET);
    const size_t read = std::fread(destination, 1, range.size, file);
    std::fclose(file);

    ensure(read == range.size, "Failed to read %s", path.c_str());

    co_await JobHop(JobLane::Main);
}
