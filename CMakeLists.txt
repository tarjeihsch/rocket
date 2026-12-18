cmake_minimum_required(VERSION 3.24)

project(Rocket LANGUAGES C CXX)

# Dist is the Release that ships: built the same way, with no debug information, and stripped.
if(CMAKE_CONFIGURATION_TYPES AND NOT "Dist" IN_LIST CMAKE_CONFIGURATION_TYPES)
    list(APPEND CMAKE_CONFIGURATION_TYPES Dist)
endif()

foreach(LANGUAGE C CXX)
    set(CMAKE_${LANGUAGE}_FLAGS_DIST "${CMAKE_${LANGUAGE}_FLAGS_RELEASE}")
endforeach()

foreach(KIND EXE SHARED STATIC)
    set(CMAKE_${KIND}_LINKER_FLAGS_DIST "${CMAKE_${KIND}_LINKER_FLAGS_RELEASE}")
endforeach()

add_link_options($<$<AND:$<CONFIG:Dist>,$<NOT:$<CXX_COMPILER_ID:MSVC>>>:-s>)

# Release and Dist link the C++ runtime statically, so a shipped game needs no Visual C++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:DebugDLL>")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(BUILD_SHARED_LIBS OFF)

# The platform, as a variable the CMake files branch on, and as a definition of 0 or 1 that
# Rocket::Core gives everything that links it.
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    set(RK_PLATFORM_WINDOWS ON CACHE INTERNAL "")
    set(RK_PLATFORM_LINUX OFF CACHE INTERNAL "")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(RK_PLATFORM_WINDOWS OFF CACHE INTERNAL "")
    set(RK_PLATFORM_LINUX ON CACHE INTERNAL "")
else()
    message(FATAL_ERROR "Rocket builds for Windows and Linux, not ${CMAKE_SYSTEM_NAME}")
endif()

if(MSVC)
    add_compile_options(/MP)
endif()

add_compile_definitions($<$<CONFIG:Debug>:RK_DEBUG=1>)
add_compile_definitions($<$<CONFIG:Release,Dist>:RK_RELEASE=1>)
add_compile_definitions($<$<CONFIG:Dist>:RK_DIST=1>)

# Rocket is used where it is built, which a game reaches with add_subdirectory(<root>), so
# these are paths into this checkout.
set(RK_PATH_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(RK_PATH_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Source")
set(RK_PATH_BINARIES "${CMAKE_CURRENT_SOURCE_DIR}/Binaries")
set(RK_PATH_ASSETS "${CMAKE_CURRENT_SOURCE_DIR}/Assets")

if(RK_PLATFORM_WINDOWS)
    set(RK_PATH_TOOLS "${RK_PATH_BINARIES}/ThirdParty/Windows")
elseif(RK_PLATFORM_LINUX)
    set(RK_PATH_TOOLS "${RK_PATH_BINARIES}/ThirdParty/Linux/bin")
endif()

set(RK_SLANGC "${RK_PATH_TOOLS}/slangc${CMAKE_EXECUTABLE_SUFFIX}")

add_compile_definitions(
    "RK_PATH_ROOT=\"${RK_PATH_ROOT}\""
    "RK_PATH_SOURCE=\"${RK_PATH_SOURCE}\""
    "RK_PATH_BINARIES=\"${RK_PATH_BINARIES}\""
    "RK_PATH_ASSETS=\"${RK_PATH_ASSETS}\""
    "RK_PATH_TOOLS=\"${RK_PATH_TOOLS}\""
)

option(RK_RHI_VULKAN "Build the Vulkan RHI backend" ON)
option(ROCKET_ENABLE_HWRT "Build hardware ray tracing: acceleration structures and their builds" ON)
option(ROCKET_BUILD_TESTS "Configure the tests, which only the tests presets turn on in their own build folder" OFF)

add_subdirectory(Source/ThirdParty/glfw EXCLUDE_FROM_ALL)
add_subdirectory(Source/ThirdParty/luajit EXCLUDE_FROM_ALL)
add_subdirectory(Source/ThirdParty/zstd EXCLUDE_FROM_ALL)
add_subdirectory(Source/ThirdParty/vulkan EXCLUDE_FROM_ALL)

# Before the modules, which add the tests that live beside their code.
if(ROCKET_BUILD_TESTS)
    enable_testing()
endif()

# rocket_compile_assets(), which a game that adds Rocket calls to cook its assets, as the tests do.
include(${CMAKE_CURRENT_SOURCE_DIR}/CMake/RocketAssetCompiler.cmake)

rocket_add_assets(TARGET RocketAssets DIRECTORY ${RK_PATH_ASSETS})

add_subdirectory(Source/Runtime/Core)
add_subdirectory(Source/Runtime/Platform)
add_subdirectory(Source/Runtime/RHI)
add_subdirectory(Source/Runtime/Graphics)
add_subdirectory(Source/Runtime/Audio)
add_subdirectory(Source/Runtime/Asset)
add_subdirectory(Source/Runtime/UI)
add_subdirectory(Source/Runtime/VM)
add_subdirectory(Source/Runtime/ECS)
add_subdirectory(Source/Runtime/Net)
add_subdirectory(Source/Developer/AssetCompiler)

if(ROCKET_BUILD_TESTS)
    add_custom_target(Tests)
    add_dependencies(Tests RHIBackendTest RHIComputeTest CoreTest ArchiveTest GraphicsTest VMTest ECSTest ECSNetTest ArchiveBench ECSScriptTest NetTest NetBench PlatformTest UIScriptTest AudioTest AssetCompilerTest)

    if(RK_RHI_VULKAN)
        add_dependencies(Tests UIHeadlessTest UIEngineScriptsTest)
    endif()
endif()

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_target_properties(glfw PROPERTIES FOLDER "ThirdParty/glfw")

# Puts every target of Rocket under the Rocket folder, so a game that adds Rocket keeps its
# own targets apart in an IDE that shows folders. A target with no folder of its own takes
# the one its directory is in under Source: Runtime or Developer.
function(rocket_set_folders directory)
    get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)

    foreach(target IN LISTS targets)
        get_target_property(folder ${target} FOLDER)

        if(NOT folder)
            file(RELATIVE_PATH folder "${RK_PATH_SOURCE}" "${directory}")
            string(REGEX REPLACE "/.*" "" folder "${folder}")

            if(folder STREQUAL "..")
                set(folder "")
            endif()
        endif()

        if(folder)
            set(folder "Rocket/${folder}")
        else()
            set(folder "Rocket")
        endif()

        set_target_properties(${target} PROPERTIES FOLDER "${folder}")
    endforeach()

    get_property(subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)

    foreach(subdirectory IN LISTS subdirectories)
        rocket_set_folders("${subdirectory}")
    endforeach()
endfunction()

rocket_set_folders("${CMAKE_CURRENT_SOURCE_DIR}")
