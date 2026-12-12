cmake_minimum_required(VERSION 3.24)

add_executable(PlatformTest PlatformTests.cpp)
target_link_libraries(PlatformTest PUBLIC Platform VM)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET PlatformTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Platform,Asset,VM")
add_test(NAME Platform COMMAND PlatformTest)
