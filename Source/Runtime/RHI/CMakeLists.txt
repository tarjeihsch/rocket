cmake_minimum_required(VERSION 3.16)

project(RHI LANGUAGES CXX)

add_library(RHI STATIC)
add_library(Rocket::RHI ALIAS RHI)

# The AMD/RenderDoc capture path is stable with acceleration structures disabled.
# Keep hardware ray tracing an explicit opt-in; software voxel rays are unaffected.
option(ROCKET_VULKAN_RAYTRACING "Enable Vulkan acceleration structures and ray queries" OFF)
target_compile_definitions(RHI PRIVATE
    ROCKET_VULKAN_RAYTRACING=$<BOOL:${ROCKET_VULKAN_RAYTRACING}>
)

file(GLOB_RECURSE RHI_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE RHI_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE RHI_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.c
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.cpp
)

target_sources(RHI PRIVATE 
    ${RHI_PUBLIC_HEADERS}
    ${RHI_PRIVATE_HEADERS}
    ${RHI_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${RHI_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${RHI_PRIVATE_HEADERS} ${RHI_PRIVATE_SOURCES})

target_include_directories(RHI
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
)

target_link_libraries(RHI
    PUBLIC
        Rocket::Core
)

# The Vulkan backend lives in Private/Vulkan, its sources guarded by the RK_RHI_VULKAN option.
target_compile_definitions(RHI PRIVATE RK_RHI_VULKAN=$<BOOL:${RK_RHI_VULKAN}>)

if(RK_RHI_VULKAN)
    target_link_libraries(RHI PRIVATE Rocket::Platform $<BUILD_INTERFACE:vulkan::vulkan>)

    option(ROCKET_VULKAN_VALIDATION "Enable Vulkan core and synchronization validation" OFF)
    if(ROCKET_VULKAN_VALIDATION)
        target_compile_definitions(RHI PRIVATE VULKAN_VALIDATION_LAYER=1)
    endif()
endif()

set_target_properties(RHI PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(ROCKET_BUILD_TESTS)
    add_subdirectory(Tests)
endif()
