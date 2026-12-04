cmake_minimum_required(VERSION 3.24)

include(CMakePackageConfigHelpers)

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
add_compile_definitions(ROCKET_BINARIES=\"${CMAKE_CURRENT_SOURCE_DIR}/Binaries\")
add_compile_definitions(ROCKET_SRC=\"${CMAKE_CURRENT_SOURCE_DIR}/Source\")
add_compile_definitions(ROCKET_CONTENT=\"${CMAKE_CURRENT_SOURCE_DIR}/Content\")

option(ROCKET_ENABLE_VULKAN "Build the Vulkan RHI backend" ON)
option(ROCKET_ENABLE_D3D12 "Build the D3D12 RHI backend" OFF)
option(ROCKET_BUILD_TESTS "Configure the tests, which only the tests presets turn on in their own build folder" OFF)

add_subdirectory(Source/ThirdParty/glfw EXCLUDE_FROM_ALL)
add_subdirectory(Source/ThirdParty/luajit EXCLUDE_FROM_ALL)
add_subdirectory(Source/ThirdParty/zstd EXCLUDE_FROM_ALL)
add_subdirectory(Source/ThirdParty/vulkan EXCLUDE_FROM_ALL)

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
    enable_testing()
    add_subdirectory(Source/Tests)
endif()

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_target_properties(glfw PROPERTIES FOLDER "ThirdParty/glfw")
set_target_properties(RocketAssetCompiler ProjectCreation ProjectCreationTool PROPERTIES FOLDER "Developer")

set(ROCKET_EXPORT_LIBS
    Core
    Platform
    RHI
	Geometry
    Graphics
    Audio
    Asset
    Physics
    VM
    ECS
)

if(ROCKET_ENABLE_VULKAN)
    list(APPEND ROCKET_EXPORT_LIBS VulkanRHI)
endif()
if(ROCKET_ENABLE_D3D12)
    list(APPEND ROCKET_EXPORT_LIBS D3D12RHI)
endif()

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/CMake/RocketConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/RocketConfig.cmake
    INSTALL_DESTINATION cmake
)

install(TARGETS ${ROCKET_EXPORT_LIBS} glfw luajit zstd
    EXPORT RocketTargets
    ARCHIVE DESTINATION lib/$<CONFIG>
    LIBRARY DESTINATION lib/$<CONFIG>
    RUNTIME DESTINATION bin
)

install(EXPORT RocketTargets
    FILE RocketTargets.cmake
    NAMESPACE Rocket::
    DESTINATION cmake
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/RocketConfig.cmake
    CMake/RocketAssetCompiler.cmake
    DESTINATION cmake
)

install(TARGETS RocketAssetCompiler
    RUNTIME DESTINATION bin
    LIBRARY DESTINATION bin
    ARCHIVE DESTINATION lib/$<CONFIG>
)
install(TARGETS ProjectCreationTool RUNTIME DESTINATION bin)
install(DIRECTORY Binaries/ThirdParty/ DESTINATION bin/ThirdParty)
install(DIRECTORY Templates/ DESTINATION Templates)
install(FILES Source/Developer/AssetCompiler/Public/AssetCompiler.h Source/Developer/AssetCompiler/Public/AssetCompilerTypes.h DESTINATION python/rocket)
install(DIRECTORY Source/Tools/rocket DESTINATION python PATTERN "__pycache__" EXCLUDE PATTERN "tests.py" EXCLUDE)
install(FILES Source/Tools/requirements.txt DESTINATION python)

foreach(module IN LISTS ROCKET_EXPORT_LIBS)
    install(DIRECTORY Source/Runtime/${module}/Public/
        DESTINATION include/${module}
        FILES_MATCHING PATTERN "*.h" PATTERN "*.hpp" PATTERN "*.hlsl")
endforeach()

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/CMake/RocketConfig.h.in
    ${CMAKE_CURRENT_BINARY_DIR}/Generated/RocketConfig.h
    @ONLY
)

install(FILES ${CMAKE_CURRENT_BINARY_DIR}/Generated/RocketConfig.h
    DESTINATION include/Rocket
)
