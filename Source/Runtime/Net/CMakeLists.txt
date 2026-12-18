cmake_minimum_required(VERSION 3.16)

project(Net LANGUAGES CXX)

add_library(Net STATIC)
add_library(Rocket::Net ALIAS Net)

file(GLOB_RECURSE NET_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
)

file(GLOB_RECURSE NET_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
)

file(GLOB_RECURSE NET_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.cpp
)

target_sources(Net PRIVATE
    ${NET_PUBLIC_HEADERS}
    ${NET_PRIVATE_HEADERS}
    ${NET_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${NET_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${NET_PRIVATE_HEADERS} ${NET_PRIVATE_SOURCES})

target_include_directories(Net
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

target_link_libraries(Net
    PUBLIC
        Rocket::Core
)

if(RK_PLATFORM_WINDOWS)
    target_link_libraries(Net PRIVATE ws2_32)
endif()

set_target_properties(Net PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(ROCKET_BUILD_TESTS)
    add_subdirectory(Tests)
endif()
