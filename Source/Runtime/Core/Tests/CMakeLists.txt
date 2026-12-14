cmake_minimum_required(VERSION 3.24)

add_executable(CoreTest CoreTests.cpp)
target_link_libraries(CoreTest PUBLIC Core)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET CoreTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core")
add_test(NAME Core COMMAND CoreTest)

add_executable(ArchiveTest ArchiveTests.cpp)
target_link_libraries(ArchiveTest PUBLIC Core)
add_test(NAME Archive COMMAND ArchiveTest)
