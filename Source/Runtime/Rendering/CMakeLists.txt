cmake_minimum_required(VERSION 3.16)

project(Rendering LANGUAGES CXX)

add_library(Rendering STATIC)
add_library(Rocket::Rendering ALIAS Rendering)

file(GLOB_RECURSE RENDERING_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE RENDERING_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE RENDERING_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/*.c
    ${CMAKE_CURRENT_LIST_DIR}/*.cpp
)

file(GLOB RENDERING_SHADERS ${RK_PATH_ASSETS}/Shaders/Rendering/*.hlsl)

target_sources(Rendering PRIVATE
    ${RENDERING_PUBLIC_HEADERS}
    ${RENDERING_PRIVATE_HEADERS}
    ${RENDERING_PRIVATE_SOURCES}
    ${RENDERING_SHADERS}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${RENDERING_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${RENDERING_PRIVATE_HEADERS} ${RENDERING_PRIVATE_SOURCES})
source_group(TREE "${RK_PATH_ASSETS}/Shaders/Rendering" PREFIX "Shaders" FILES ${RENDERING_SHADERS})
set_source_files_properties(${RENDERING_SHADERS} PROPERTIES HEADER_FILE_ONLY ON)

target_include_directories(Rendering
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

target_link_libraries(Rendering
    PUBLIC
        Rocket::Core
        Rocket::RHI
        Rocket::Graphics
    PRIVATE
        Rocket::Asset
)

set_target_properties(Rendering PROPERTIES POSITION_INDEPENDENT_CODE ON)
