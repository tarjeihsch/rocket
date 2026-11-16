add_executable(ColorTest Color.cpp)
target_link_libraries(ColorTest PUBLIC Core)

add_executable(DelegateTest Delegate.cpp)
target_link_libraries(DelegateTest PUBLIC Core)

add_executable(JobSystemTest JobSystem.cpp)
target_link_libraries(JobSystemTest PUBLIC Core)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET JobSystemTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core")

add_executable(JobCounterTest JobCounter.cpp)
target_link_libraries(JobCounterTest PUBLIC Core)

add_executable(FrameAllocatorTest FrameAllocator.cpp)
target_link_libraries(FrameAllocatorTest PUBLIC Core)

add_executable(TaskTest Task.cpp)
target_link_libraries(TaskTest PUBLIC Core)

add_executable(ParallelForTest ParallelFor.cpp)
target_link_libraries(ParallelForTest PUBLIC Core)

add_executable(BlockAllocatorTest BlockAllocator.cpp)
target_link_libraries(BlockAllocatorTest PUBLIC Core)

add_executable(StatsTest Stats.cpp)
target_link_libraries(StatsTest PUBLIC Core)
