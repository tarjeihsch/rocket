cmake_minimum_required(VERSION 3.16)

project(VM LANGUAGES CXX)

add_library(VM STATIC)
add_library(Rocket::VM ALIAS VM)

file(GLOB_RECURSE VM_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE VM_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE VM_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.c
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.cpp
)

target_sources(VM PRIVATE
    ${VM_PUBLIC_HEADERS}
    ${VM_PRIVATE_HEADERS}
    ${VM_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${VM_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${VM_PRIVATE_HEADERS} ${VM_PRIVATE_SOURCES})

target_include_directories(VM
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

# No public header names a Lua type beyond a forward declaration, so the Lua headers
# stay with this module. A script is an asset, which its public header declares.
target_link_libraries(VM
    PUBLIC
        Rocket::Core
        Rocket::Asset
    PRIVATE
        Rocket::ECS
        luajit
)

set_target_properties(VM PROPERTIES POSITION_INDEPENDENT_CODE ON)

# The scripts find the C bridge in ffi.C, which on Linux sees only the symbols the program
# exports. On Windows the *_API macros export them.
if(RK_PLATFORM_LINUX)
    target_link_options(VM INTERFACE "LINKER:--export-dynamic")
endif()

if(ROCKET_BUILD_TESTS)
    add_subdirectory(Tests)
endif()
