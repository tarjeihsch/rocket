cmake_minimum_required(VERSION 3.16)

project(RocketCook LANGUAGES CXX)

add_library(RocketCook SHARED)

file(GLOB_RECURSE COOK_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE COOK_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE COOK_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/*.c
    ${CMAKE_CURRENT_LIST_DIR}/*.cpp
)

target_sources(RocketCook PRIVATE
    ${COOK_PUBLIC_HEADERS}
    ${COOK_PRIVATE_HEADERS}
    ${COOK_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${COOK_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${COOK_PRIVATE_HEADERS} ${COOK_PRIVATE_SOURCES})

target_include_directories(RocketCook
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

target_link_libraries(RocketCook
    PRIVATE
        Rocket::Core
        Rocket::Asset
        Rocket::Graphics
        Rocket::VM
        Rocket::ECS
)
