cmake_minimum_required(VERSION 3.16)

project(Core LANGUAGES CXX)

add_library(Core STATIC)
add_library(Rocket::Core ALIAS Core)

file(GLOB_RECURSE CORE_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE CORE_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE CORE_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.c
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.cpp
)

target_sources(Core PRIVATE
    ${CORE_PUBLIC_HEADERS}
    ${CORE_PRIVATE_HEADERS}
    ${CORE_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${CORE_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${CORE_PRIVATE_HEADERS} ${CORE_PRIVATE_SOURCES})

target_include_directories(Core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

target_compile_definitions(Core
    PUBLIC
        RK_PLATFORM_WINDOWS=$<BOOL:${RK_PLATFORM_WINDOWS}>
        RK_PLATFORM_LINUX=$<BOOL:${RK_PLATFORM_LINUX}>
)

# GCC only enables sibling-call optimization at -O2; C++20 coroutine symmetric transfer
# relies on it at lower optimization levels to avoid overflowing the stack on deep chains.
target_compile_options(Core
    PUBLIC
        $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:GNU>>:-foptimize-sibling-calls>
)

set_target_properties(Core PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(ROCKET_BUILD_TESTS)
    add_subdirectory(Tests)
endif()
