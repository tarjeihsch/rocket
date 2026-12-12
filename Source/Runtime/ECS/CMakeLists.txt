cmake_minimum_required(VERSION 3.16)

project(ECS LANGUAGES CXX)

add_library(ECS STATIC)
add_library(Rocket::ECS ALIAS ECS)

file(GLOB_RECURSE ECS_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE ECS_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE ECS_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.c
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.cpp
)

target_sources(ECS PRIVATE
    ${ECS_PUBLIC_HEADERS}
    ${ECS_PRIVATE_HEADERS}
    ${ECS_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${ECS_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${ECS_PRIVATE_HEADERS} ${ECS_PRIVATE_SOURCES})

target_include_directories(ECS
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

# The worlds and their components, and the bridge that gives them to the scripts. The VM
# finds the bridge by name through the FFI, so ECS does not link it.
target_link_libraries(ECS
    PUBLIC
        Rocket::Core
        Rocket::Asset
)

set_target_properties(ECS PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(ROCKET_BUILD_TESTS)
    add_subdirectory(Tests)
endif()
