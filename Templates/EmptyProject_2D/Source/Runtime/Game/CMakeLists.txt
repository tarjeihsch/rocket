cmake_minimum_required(VERSION 3.16)

project(Game LANGUAGES CXX)

if(GAME_BUILD_SHARED)
    add_library(Game SHARED)
else()
    add_library(Game STATIC)
endif()
add_library(Game::Game ALIAS Game)

file(GLOB_RECURSE GAME_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE GAME_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE GAME_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/*.c
    ${CMAKE_CURRENT_LIST_DIR}/*.cpp
)

target_sources(Game PRIVATE
    ${GAME_PUBLIC_HEADERS}
    ${GAME_PRIVATE_HEADERS}
    ${GAME_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${GAME_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${GAME_PRIVATE_HEADERS} ${GAME_PRIVATE_SOURCES})

target_include_directories(Game
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Private>
)

if(GAME_BUILD_SHARED)
    # Rocket is linked into Game.dll alone, and Main gets only its headers, so there is one
    # of each of Rocket's globals, such as the job system and the world.
    target_link_libraries(Game
        PRIVATE
            ${ROCKET_LIBRARIES}
        INTERFACE
            "$<COMPILE_ONLY:${ROCKET_LIBRARIES}>"
    )
else()
    target_link_libraries(Game
        PUBLIC
            ${ROCKET_LIBRARIES}
    )
endif()

set_target_properties(Game PROPERTIES POSITION_INDEPENDENT_CODE ON)
