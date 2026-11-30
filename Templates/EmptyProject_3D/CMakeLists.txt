cmake_minimum_required(VERSION 3.27)

project({{Name}} CXX)

# Dist is the Release that ships: built the same way, with no debug information, and stripped.
# It packs the cooked assets into Assets.pak, where every other configuration cooks them loose.
if(CMAKE_CONFIGURATION_TYPES AND NOT "Dist" IN_LIST CMAKE_CONFIGURATION_TYPES)
    list(APPEND CMAKE_CONFIGURATION_TYPES Dist)
endif()

set(CMAKE_CXX_FLAGS_DIST "${CMAKE_CXX_FLAGS_RELEASE}")

foreach(KIND EXE SHARED STATIC)
    set(CMAKE_${KIND}_LINKER_FLAGS_DIST "${CMAKE_${KIND}_LINKER_FLAGS_RELEASE}")
endforeach()

add_link_options($<$<AND:$<CONFIG:Dist>,$<NOT:$<CXX_COMPILER_ID:MSVC>>>:-s>)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# Rocket is installed in one configuration, built with the release runtime, which every
# configuration of the game links. MSVC cannot mix it with the debug runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/Binaries/$<CONFIG>)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/Binaries/$<CONFIG>)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/Binaries/$<CONFIG>)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
    add_compile_options(/MP)
endif()

find_package(Rocket REQUIRED)

# Builds the game as Game.dll, which Main loads and the editor hooks onto. Off, it is a
# static library that Main links in whole.
option(GAME_BUILD_SHARED "Build the game as a shared library" OFF)

# The Rocket libraries the game is made of. Their modules are found by name, so the
# program they are linked into, Game.dll or Main, links them in whole.
set(ROCKET_LIBRARIES Rocket::Core Rocket::Platform Rocket::RHI Rocket::Asset Rocket::Graphics Rocket::Physics Rocket::Audio Rocket::VM Rocket::ECS)
list(JOIN ROCKET_LIBRARIES "," ROCKET_WHOLE_ARCHIVE)
set(ROCKET_WHOLE_ARCHIVE "WHOLE_ARCHIVE,${ROCKET_WHOLE_ARCHIVE}")

add_subdirectory(Source/Runtime/Game)
add_subdirectory(Source/Runtime/Main)

if(GAME_BUILD_SHARED)
    set_property(TARGET Game PROPERTY LINK_LIBRARY_OVERRIDE ${ROCKET_WHOLE_ARCHIVE})
else()
    set_property(TARGET Main PROPERTY LINK_LIBRARY_OVERRIDE ${ROCKET_WHOLE_ARCHIVE})
endif()

rocket_compile_assets(
    TARGET Assets
    PROGRAM Main
    MOUNTS "Game=${CMAKE_SOURCE_DIR}/Assets" "Rocket=${ROCKET_ASSETS_DIR}"
    OUTPUT_DIR "${CMAKE_BINARY_DIR}/Binaries/$<CONFIG>/Assets"
    CACHE_DIR "${CMAKE_BINARY_DIR}/Saved/AssetCompiler/$<CONFIG>"
    SCHEMA_TARGET Main
    SESSION_FILE "${CMAKE_BINARY_DIR}/Binaries/$<CONFIG>/AssetCompilerSession.txt"
)
