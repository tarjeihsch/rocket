cmake_minimum_required(VERSION 3.23)

include(CMakePackageConfigHelpers)

project(Rocket LANGUAGES C CXX)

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
add_compile_definitions($<$<CONFIG:Release>:RK_RELEASE=1>)
add_compile_definitions(ROCKET_BINARIES=\"${CMAKE_CURRENT_SOURCE_DIR}/Binaries\")
add_compile_definitions(ROCKET_SRC=\"${CMAKE_CURRENT_SOURCE_DIR}/Source\")
add_compile_definitions(ROCKET_CONTENT=\"${CMAKE_CURRENT_SOURCE_DIR}/Content\")

# Third Party modules
option(ROCKET_ENABLE_VULKAN "Build the Vulkan RHI backend" ON)
option(ROCKET_ENABLE_D3D12 "Build the D3D12 RHI backend" ${WIN32})
if(ROCKET_ENABLE_D3D12 AND NOT WIN32)
    message(FATAL_ERROR "D3D12 requires Windows")
endif()
add_subdirectory(Source/ThirdParty/glfw EXCLUDE_FROM_ALL)
if(ROCKET_ENABLE_VULKAN)
    add_subdirectory(Source/ThirdParty/vulkan EXCLUDE_FROM_ALL)
endif()
add_subdirectory(Source/ThirdParty/luajit EXCLUDE_FROM_ALL)

# Rocket modules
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
add_subdirectory(Source/Runtime/Asset)
add_subdirectory(Source/Runtime/Physics)
add_subdirectory(Source/Runtime/VM)
add_subdirectory(Source/Runtime/ECS)
add_subdirectory(Source/Developer/AssetCompiler)

enable_testing()
option(ROCKET_BUILD_RHI_TESTS "Build RHI hardware and shader conformance tests" OFF)
if(ROCKET_BUILD_RHI_TESTS)
    add_subdirectory(Source/Tests/RHI)
endif()
add_subdirectory(Source/Tests/Core)
add_test(NAME Color COMMAND ColorTest)
add_test(NAME Delegate COMMAND DelegateTest)
add_test(NAME JobSystem COMMAND JobSystemTest)
add_test(NAME JobCounter COMMAND JobCounterTest)
add_test(NAME FrameAllocator COMMAND FrameAllocatorTest)
add_test(NAME Task COMMAND TaskTest)
add_test(NAME ParallelFor COMMAND ParallelForTest)
add_test(NAME BlockAllocator COMMAND BlockAllocatorTest)
add_test(NAME Stats COMMAND StatsTest)

add_subdirectory(Source/Tests/Graphics)
add_test(NAME FrameQueues COMMAND FrameQueuesTest)

add_subdirectory(Source/Tests/VM)
add_test(NAME VM COMMAND VMTest)

add_subdirectory(Source/Tests/ECS)
add_test(NAME ECS COMMAND ECSTest)
add_test(NAME ECSScript COMMAND ECSScriptTest)

add_subdirectory(Source/Tests/Platform)
add_test(NAME Platform COMMAND PlatformTest)

add_subdirectory(Source/Tests/UI)
add_test(NAME UI COMMAND UIScriptTest)

add_subdirectory(Source/Tests/AssetCompiler)
add_test(NAME AssetCompiler COMMAND AssetCompilerTest)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
set_target_properties(glfw PROPERTIES FOLDER "ThirdParty/glfw")

set(ROCKET_EXPORT_LIBS
    Core
    Platform
    RHI
	Geometry
    Graphics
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

# One DLL that holds the modules, for a host such as the editor that loads the engine and
# calls its C bridges. The modules stay static libraries. The ones with C bridges are
# linked in whole, so that the bridges nothing in the DLL calls are kept and exported, and
# the others come in as they are depended on. LuaJIT is linked in too, and its ffi.C
# searches the module it is in, so the scripts still find the bridges.
option(ROCKET_BUILD_SHARED "Build Rocket as one DLL that exports the C bridges of its modules" OFF)
if(ROCKET_BUILD_SHARED)
    if(CMAKE_VERSION VERSION_LESS 3.24)
        message(FATAL_ERROR "ROCKET_BUILD_SHARED needs CMake 3.24 to link the modules in whole")
    endif()

    # A library needs a source of its own, and the modules hold all of the code.
    set(ROCKET_SHARED_SOURCE ${CMAKE_CURRENT_BINARY_DIR}/Generated/RocketShared.cpp)
    file(WRITE ${ROCKET_SHARED_SOURCE} "// The modules of Rocket.dll are linked in whole from their static libraries.\n")

    add_library(Rocket SHARED ${ROCKET_SHARED_SOURCE})
    add_library(Rocket::Rocket ALIAS Rocket)
    set(ROCKET_BRIDGE_LIBS Core Platform Graphics Asset VM ECS)
    target_link_libraries(Rocket PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,${ROCKET_BRIDGE_LIBS}>")

    install(TARGETS Rocket
        EXPORT RocketTargets
        ARCHIVE DESTINATION lib/$<CONFIG>
        LIBRARY DESTINATION lib/$<CONFIG>
        RUNTIME DESTINATION bin
    )
endif()

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/CMake/RocketConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/RocketConfig.cmake
    INSTALL_DESTINATION cmake
)

install(TARGETS ${ROCKET_EXPORT_LIBS} glfw luajit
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
install(DIRECTORY Binaries/ThirdParty/ DESTINATION bin/ThirdParty)
install(FILES Source/Developer/AssetCompiler/Public/AssetCompiler.h Source/Developer/AssetCompiler/Public/AssetCompilerTypes.h DESTINATION python/rocket)
install(DIRECTORY Source/Tools/rocket DESTINATION python PATTERN "__pycache__" EXCLUDE)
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
