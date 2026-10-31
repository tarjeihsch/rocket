cmake_minimum_required(VERSION 3.23)

# Also buildable independently, before changing the RHI contract.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(RHINativePointerTests LANGUAGES CXX)
endif()

enable_testing()
find_program(RHI_DXC dxc REQUIRED)
find_program(RHI_SLANGC slangc)

add_test(NAME VulkanShaderBufferPointers
    COMMAND ${RHI_DXC} -T cs_6_6 -E main -spirv
        -fspv-target-env=vulkan1.3
        -Fo ${CMAKE_CURRENT_BINARY_DIR}/ShaderBufferPointers.spv
        ${CMAKE_CURRENT_SOURCE_DIR}/ShaderBufferPointers.hlsl)

add_test(NAME VulkanBufferAddressHelpers
    COMMAND ${RHI_DXC} -T cs_6_6 -E main -spirv
        -fspv-target-env=vulkan1.3
        -Fo ${CMAKE_CURRENT_BINARY_DIR}/BufferAddressHelpers.spv
        ${CMAKE_CURRENT_SOURCE_DIR}/BufferAddressHelpers.hlsl)

if(RHI_SLANGC)
    add_test(NAME SlangVulkanShaderBufferPointers
        COMMAND ${RHI_SLANGC} ${CMAKE_CURRENT_SOURCE_DIR}/ShaderBufferPointers.slang
            -entry main -stage compute -target spirv -profile spirv_1_6
            -o ${CMAKE_CURRENT_BINARY_DIR}/SlangShaderBufferPointers.spv)
endif()

if(TARGET RHI)
    add_executable(RHIBackendTest Backend.cpp)
    target_link_libraries(RHIBackendTest PRIVATE Rocket::RHI)
    add_test(NAME RHIBackend COMMAND RHIBackendTest)
endif()