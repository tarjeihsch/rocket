cmake_minimum_required(VERSION 3.24)

add_executable(NetTest NetTests.cpp)
target_link_libraries(NetTest PUBLIC Net)
target_include_directories(NetTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../Private)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET NetTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Net")
add_test(NAME Net COMMAND NetTest)
