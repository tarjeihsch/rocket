cmake_minimum_required(VERSION 3.24)

project(Main LANGUAGES CXX)

add_executable(Main)
add_executable(Game::Main ALIAS Main)

file(GLOB_RECURSE MAIN_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE MAIN_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/*.c
    ${CMAKE_CURRENT_LIST_DIR}/*.cpp
)

target_sources(Main PRIVATE
    ${MAIN_PRIVATE_HEADERS}
    ${MAIN_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${MAIN_PRIVATE_HEADERS} ${MAIN_PRIVATE_SOURCES})

target_include_directories(Main
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Private>
)

if(GAME_BUILD_SHARED)
    target_link_libraries(Main
        PUBLIC
            Game::Game
    )
else()
    target_link_libraries(Main
        PUBLIC
            # Whole, so the objects that only register themselves, as a CExec, a CVar or a
            # module does, are linked.
            $<LINK_LIBRARY:WHOLE_ARCHIVE,Game::Game>
    )
endif()

set_target_properties(Main PROPERTIES POSITION_INDEPENDENT_CODE ON)
