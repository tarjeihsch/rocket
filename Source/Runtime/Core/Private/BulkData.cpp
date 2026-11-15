#include <BulkData.h>

#include <Assertion.h>

Task<void> BulkReader::Read(BulkData range, void* destination) const
{
    co_await JobHop(JobLane::Worker);

    ensure(source.Read(section_offset + range.offset, destination, range.size), "Failed to read %s", path.c_str());

    co_await JobHop(JobLane::Main);
}
