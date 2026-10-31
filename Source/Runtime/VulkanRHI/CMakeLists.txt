cmake_minimum_required(VERSION 3.16)

project(VulkanRHI LANGUAGES CXX)

add_library(VulkanRHI STATIC)
add_library(Rocket::VulkanRHI ALIAS VulkanRHI)

file(GLOB_RECURSE VULKANRHI_PUBLIC_HEADERS ${CMAKE_CURRENT_LIST_DIR}/Public/*.h)
file(GLOB_RECURSE VULKANRHI_PRIVATE_HEADERS ${CMAKE_CURRENT_LIST_DIR}/Private/*.h)
file(GLOB_RECURSE VULKANRHI_PRIVATE_SOURCES ${CMAKE_CURRENT_LIST_DIR}/Private/*.cpp)

target_sources(VulkanRHI PRIVATE
    ${VULKANRHI_PUBLIC_HEADERS}
    ${VULKANRHI_PRIVATE_HEADERS}
    ${VULKANRHI_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public" PREFIX "Public" FILES ${VULKANRHI_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${VULKANRHI_PRIVATE_HEADERS} ${VULKANRHI_PRIVATE_SOURCES})

target_include_directories(VulkanRHI
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
        $<INSTALL_INTERFACE:include/VulkanRHI>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
        ${CMAKE_CURRENT_SOURCE_DIR}/../RHI/Public
)

# Backends consume RHI's headers; only the facade links backend implementations.
# Linking the RHI target here would introduce a static-library dependency cycle.
target_link_libraries(VulkanRHI PRIVATE
    Rocket::Core
    Rocket::Platform
    $<BUILD_INTERFACE:vulkan::vulkan>
)

set_target_properties(VulkanRHI PROPERTIES POSITION_INDEPENDENT_CODE ON)

option(ROCKET_VULKAN_VALIDATION "Enable Vulkan core and synchronization validation" OFF)
if(ROCKET_VULKAN_VALIDATION)
    target_compile_definitions(VulkanRHI PRIVATE VULKAN_VALIDATION_LAYER=1)
endif()
