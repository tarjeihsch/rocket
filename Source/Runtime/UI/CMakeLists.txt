cmake_minimum_required(VERSION 3.16)

project(UI LANGUAGES CXX)

add_library(UI STATIC)
add_library(Rocket::UI ALIAS UI)

file(GLOB_RECURSE UI_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE UI_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE UI_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.c
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.cpp
)

file(GLOB UI_SHADERS ${RK_PATH_ASSETS}/Shaders/UI/*.hlsl)

target_sources(UI PRIVATE
    ${UI_PUBLIC_HEADERS}
    ${UI_PRIVATE_HEADERS}
    ${UI_PRIVATE_SOURCES}
    ${UI_SHADERS}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${UI_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${UI_PRIVATE_HEADERS} ${UI_PRIVATE_SOURCES})
source_group(TREE "${RK_PATH_ASSETS}/Shaders/UI" PREFIX "Shaders" FILES ${UI_SHADERS})
set_source_files_properties(${UI_SHADERS} PROPERTIES HEADER_FILE_ONLY ON)

target_include_directories(UI
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

target_link_libraries(UI
    PUBLIC
        Rocket::Core
        Rocket::Platform
        Rocket::Graphics
    PRIVATE
        Rocket::Asset
        Rocket::VM
)

set_target_properties(UI PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(ROCKET_BUILD_TESTS)
    add_subdirectory(Tests)
endif()
