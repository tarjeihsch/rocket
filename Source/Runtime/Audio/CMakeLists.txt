cmake_minimum_required(VERSION 3.16)

project(Audio LANGUAGES CXX)

add_library(Audio STATIC)
add_library(Rocket::Audio ALIAS Audio)

file(GLOB_RECURSE AUDIO_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE AUDIO_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE AUDIO_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.cpp
)

target_sources(Audio PRIVATE
    ${AUDIO_PUBLIC_HEADERS}
    ${AUDIO_PRIVATE_HEADERS}
    ${AUDIO_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${AUDIO_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${AUDIO_PRIVATE_HEADERS} ${AUDIO_PRIVATE_SOURCES})

target_include_directories(Audio
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

target_link_libraries(Audio
    PUBLIC
        Rocket::Core
    PRIVATE
        Rocket::Asset
)

# The output device: WASAPI on Windows and ALSA on Linux.
if(WIN32)
    target_link_libraries(Audio PRIVATE ole32 avrt)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(ALSA REQUIRED)
    target_link_libraries(Audio PRIVATE ALSA::ALSA)
endif()

set_target_properties(Audio PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(ROCKET_BUILD_TESTS)
    add_subdirectory(Tests)
endif()
