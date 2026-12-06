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

# Rocket is built with the game, in the same configuration, so they share the runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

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

# Rocket is built with the game, from the Rocket checkout the game was created from.
set(ROCKET_ROOT "" CACHE PATH "The Rocket checkout the game builds with")

if(NOT EXISTS "${ROCKET_ROOT}/CMakeLists.txt")
    message(FATAL_ERROR "ROCKET_ROOT is '${ROCKET_ROOT}', which is not a Rocket checkout. Set it with -DROCKET_ROOT=<path>.")
endif()

add_subdirectory(${ROCKET_ROOT} Rocket EXCLUDE_FROM_ALL)

# Builds the game as Game.dll, which Main loads and the editor hooks onto. Off, it is a
# static library that Main links in whole.
option(GAME_BUILD_SHARED "Build the game as a shared library" OFF)

# The Rocket libraries the game is made of. Their modules are found by name, so the
# program they are linked into, Game.dll or Main, links them in whole.
set(ROCKET_LIBRARIES Rocket::Core Rocket::Platform Rocket::RHI Rocket::Asset Rocket::Graphics Rocket::Rendering Rocket::UI Rocket::Physics Rocket::Audio Rocket::VM Rocket::ECS)

# Rocket::Core and the rest are aliases, which LINK_LIBRARY_OVERRIDE does not match, so it
# names the targets they alias.
set(ROCKET_TARGETS "")
foreach(LIBRARY IN LISTS ROCKET_LIBRARIES)
    get_target_property(ROCKET_TARGET ${LIBRARY} ALIASED_TARGET)
    list(APPEND ROCKET_TARGETS ${ROCKET_TARGET})
endforeach()
list(JOIN ROCKET_TARGETS "," ROCKET_WHOLE_ARCHIVE)
set(ROCKET_WHOLE_ARCHIVE "WHOLE_ARCHIVE,${ROCKET_WHOLE_ARCHIVE}")

# The game's targets, from here on, go under the Game folder, apart from Rocket's, in an IDE
# that shows folders.
set(CMAKE_FOLDER Game)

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
    MOUNTS "Game=${CMAKE_SOURCE_DIR}/Assets" "Rocket=${ROCKET_ROOT}/Assets"
    OUTPUT_DIR "${CMAKE_BINARY_DIR}/Binaries/$<CONFIG>/Assets"
    CACHE_DIR "${CMAKE_BINARY_DIR}/Saved/AssetCompiler/$<CONFIG>"
    SCHEMA_TARGET Main
    SESSION_FILE "${CMAKE_BINARY_DIR}/Binaries/$<CONFIG>/AssetCompilerSession.txt"
)
