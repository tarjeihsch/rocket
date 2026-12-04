cmake_minimum_required(VERSION 3.16)

project(ProjectCreationTool LANGUAGES CXX)

# The tool's logic, which the tool and its test link.
add_library(ProjectCreation STATIC
    ${CMAKE_CURRENT_LIST_DIR}/Private/ProjectCreation.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/ProjectCreation.cpp
)

target_include_directories(ProjectCreation PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Private)
target_link_libraries(ProjectCreation PUBLIC Rocket::Core)

add_executable(ProjectCreationTool ${CMAKE_CURRENT_LIST_DIR}/Private/Main.cpp)
target_link_libraries(ProjectCreationTool PRIVATE ProjectCreation)
