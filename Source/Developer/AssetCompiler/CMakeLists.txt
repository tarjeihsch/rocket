cmake_minimum_required(VERSION 3.16)

project(AssetCompiler LANGUAGES CXX)

add_library(RocketAssetCompiler SHARED)

file(GLOB_RECURSE ASSET_COMPILER_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE ASSET_COMPILER_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE ASSET_COMPILER_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/*.c
    ${CMAKE_CURRENT_LIST_DIR}/*.cpp
)

target_sources(RocketAssetCompiler PRIVATE
    ${ASSET_COMPILER_PUBLIC_HEADERS}
    ${ASSET_COMPILER_PRIVATE_HEADERS}
    ${ASSET_COMPILER_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${ASSET_COMPILER_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${ASSET_COMPILER_PRIVATE_HEADERS} ${ASSET_COMPILER_PRIVATE_SOURCES})

target_include_directories(RocketAssetCompiler
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/Public
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

target_link_libraries(RocketAssetCompiler
    PRIVATE
        Rocket::Core
        Rocket::Asset
        Rocket::Graphics
        Rocket::Audio
        Rocket::VM
        Rocket::ECS
        zstd
)
