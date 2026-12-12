cmake_minimum_required(VERSION 3.24)

add_executable(AudioTest AudioTests.cpp)
target_link_libraries(AudioTest PUBLIC Audio Asset VM)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET AudioTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Asset,Audio,VM")
add_test(NAME Audio COMMAND AudioTest)
