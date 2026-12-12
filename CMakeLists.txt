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

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(BUILD_SHARED_LIBS OFF)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_compile_definitions(RK_PLATFORM_LINUX)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
	add_compile_options(/MP)
    add_compile_definitions(RK_PLATFORM_WINDOWS)
endif()

add_compile_definitions($<$<CONFIG:Debug>:RK_DEBUG=1>)
add_compile_definitions($<$<CONFIG:Release,Dist>:RK_RELEASE=1>)

# Rocket is used where it is built, which a game reaches with add_subdirectory(<root>), so
# these are paths into this checkout.
set(RK_PATH_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(RK_PATH_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/Source")
set(RK_PATH_TEMPLATES "${CMAKE_CURRENT_SOURCE_DIR}/Templates")
set(RK_PATH_BINARIES "${CMAKE_CURRENT_SOURCE_DIR}/Binaries")
set(RK_PATH_ASSETS "${CMAKE_CURRENT_SOURCE_DIR}/Assets")

add_compile_definitions(
    "RK_PATH_ROOT=\"${RK_PATH_ROOT}\""
    "RK_PATH_SOURCE=\"${RK_PATH_SOURCE}\""
    "RK_PATH_TEMPLATES=\"${RK_PATH_TEMPLATES}\""
    "RK_PATH_BINARIES=\"${RK_PATH_BINARIES}\""
    "RK_PATH_ASSETS=\"${RK_PATH_ASSETS}\""
)

option(ROCKET_ENABLE_VULKAN "Build the Vulkan RHI backend" ON)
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

add_subdirectory(Source/Runtime/Core)
add_subdirectory(Source/Runtime/Platform)
if(ROCKET_ENABLE_VULKAN)
    add_subdirectory(Source/Runtime/VulkanRHI)
endif()
add_subdirectory(Source/Runtime/RHI)
add_subdirectory(Source/Runtime/Graphics)
add_subdirectory(Source/Runtime/Audio)
add_subdirectory(Source/Runtime/Asset)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Source/Runtime/Rendering/CMakeLists.txt")
    add_subdirectory(Source/Runtime/Rendering)
endif()
add_subdirectory(Source/Runtime/UI)
add_subdirectory(Source/Runtime/Physics)
add_subdirectory(Source/Runtime/VM)
add_subdirectory(Source/Runtime/ECS)
if(TARGET Rendering)
    add_subdirectory(Source/Developer/AssetCompiler)
endif()
add_subdirectory(Source/Developer/ProjectCreationTool)

# rocket_compile_assets(), which a game that adds Rocket calls to cook its assets, as the tests do.
include(${CMAKE_CURRENT_SOURCE_DIR}/CMake/RocketAssetCompiler.cmake)

if(ROCKET_BUILD_TESTS)
    add_subdirectory(Source/Tests)
endif()

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_target_properties(glfw PROPERTIES FOLDER "ThirdParty/glfw")

# Puts every target of Rocket under the Rocket folder, so a game that adds Rocket keeps its
# own targets apart in an IDE that shows folders. A target with no folder of its own takes
# the one its directory is in under Source: Runtime, Developer or Tests.
function(rocket_set_folders directory)
    get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)

    foreach(target IN LISTS targets)
        get_target_property(folder ${target} FOLDER)

        if(NOT folder)
            file(RELATIVE_PATH folder "${RK_PATH_SOURCE}" "${directory}")
            string(REGEX REPLACE "/.*" "" folder "${folder}")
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
