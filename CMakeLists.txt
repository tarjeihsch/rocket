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
option(ROCKET_ENABLE_D3D12 "Build the D3D12 RHI backend" OFF)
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
if(ROCKET_ENABLE_D3D12)
    add_subdirectory(Source/Runtime/D3D12RHI)
endif()
add_subdirectory(Source/Runtime/RHI)
add_subdirectory(Source/Runtime/Geometry)
add_subdirectory(Source/Runtime/Graphics)
add_subdirectory(Source/Runtime/Audio)
add_subdirectory(Source/Runtime/Asset)
add_subdirectory(Source/Runtime/Physics)
add_subdirectory(Source/Runtime/VM)
add_subdirectory(Source/Runtime/ECS)
add_subdirectory(Source/Developer/AssetCompiler)
add_subdirectory(Source/Developer/ProjectCreationTool)

if(ROCKET_BUILD_TESTS)
    add_subdirectory(Source/Tests)
endif()

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_target_properties(glfw PROPERTIES FOLDER "ThirdParty/glfw")
set_target_properties(RocketAssetCompilationTool ProjectCreationTool PROPERTIES FOLDER "Developer")

# rocket_compile_assets(), which a game that adds Rocket calls to cook its assets.
include(${CMAKE_CURRENT_SOURCE_DIR}/CMake/RocketAssetCompiler.cmake)
