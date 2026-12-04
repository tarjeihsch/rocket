cmake_minimum_required(VERSION 3.16)

project(ProjectCreationTool LANGUAGES CXX)

set(PROJECT_CREATION_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/Private/ProjectCreation.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/ProjectCreation.cpp
)

add_executable(ProjectCreationTool ${PROJECT_CREATION_SOURCES} ${CMAKE_CURRENT_LIST_DIR}/Private/Main.cpp)

set(PROJECT_CREATION_TARGETS ProjectCreationTool)

# The test builds the tool's code into a program of its own, with Tests/Main.cpp in place of
# the tool's Main.cpp.
if(ROCKET_BUILD_TESTS)
    add_executable(ProjectCreationTest ${PROJECT_CREATION_SOURCES} ${CMAKE_CURRENT_LIST_DIR}/Tests/Main.cpp)
    target_compile_definitions(ProjectCreationTest PRIVATE
        ROCKET_TEMPLATES="${Rocket_SOURCE_DIR}/Templates"
        PROJECT_CREATION_TEST_DIRECTORY="$<TARGET_FILE_DIR:ProjectCreationTest>/ProjectCreationTestOutput"
    )
    add_test(NAME ProjectCreation COMMAND ProjectCreationTest)

    list(APPEND PROJECT_CREATION_TARGETS ProjectCreationTest)
endif()

foreach(target IN LISTS PROJECT_CREATION_TARGETS)
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private)
    target_link_libraries(${target} PRIVATE Rocket::Core)
endforeach()
