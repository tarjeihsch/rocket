cmake_minimum_required(VERSION 3.24)

add_executable(VMTest VMTests.cpp)
target_link_libraries(VMTest PUBLIC VM)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET VMTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Asset,VM")
add_test(NAME VM COMMAND VMTest)
