cmake_minimum_required(VERSION 3.23)

# Also buildable independently, before changing the RHI contract.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(RHINativePointerTests LANGUAGES CXX)
endif()

enable_testing()
# The shader compiler Rocket ships.
set(RHI_SLANGC ${CMAKE_CURRENT_SOURCE_DIR}/../../../Binaries/ThirdParty/slangc.exe)

add_test(NAME VulkanShaderBufferPointers
    COMMAND ${RHI_SLANGC} ${CMAKE_CURRENT_SOURCE_DIR}/ShaderBufferPointers.slang
        -entry main -stage compute -target spirv -profile spirv_1_6
        -o ${CMAKE_CURRENT_BINARY_DIR}/ShaderBufferPointers.spv)

if(TARGET RHI)
    add_executable(RHIBackendTest Backend.cpp)
    target_link_libraries(RHIBackendTest PRIVATE Rocket::RHI)
    add_test(NAME RHIBackend COMMAND RHIBackendTest)

    # Graphics without a window, as the editor runs it, which renders through Vulkan.
    if(ROCKET_ENABLE_VULKAN)
        add_executable(RHIHeadlessTest Headless.cpp)
        target_link_libraries(RHIHeadlessTest PRIVATE Rocket::Graphics Rocket::Platform)

        # Whole, so the modules the test finds by name are linked.
        set_property(TARGET RHIHeadlessTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Platform,RHI,Graphics")
        add_test(NAME VulkanHeadless COMMAND RHIHeadlessTest)
    endif()

    add_executable(RHIComputeTest Compute.cpp)
    target_link_libraries(RHIComputeTest PRIVATE Rocket::RHI)
    add_executable(RHIFrameAllocatorTest FrameAllocator.cpp)
    target_link_libraries(RHIFrameAllocatorTest PRIVATE Rocket::Graphics)

    if(ROCKET_ENABLE_VULKAN)
        set(shader_options -stage compute -entry CSMain -target spirv -profile sm_6_6+spirv_1_6 -fvk-use-entrypoint-name)
        foreach(shader IN ITEMS Write Read)
            set(shader_definitions)
            if(shader STREQUAL "Read")
                set(shader_definitions -DRHI_READ_TEXTURE=1)
            endif()
            set(shader_output ${CMAKE_CURRENT_BINARY_DIR}/Vulkan${shader}.spv)
            add_custom_command(OUTPUT ${shader_output}
                COMMAND ${RHI_SLANGC} ${shader_options} ${shader_definitions}
                    -o ${shader_output} ${CMAKE_CURRENT_SOURCE_DIR}/Compute.hlsl
                DEPENDS Compute.hlsl
                VERBATIM)
            list(APPEND compute_shaders ${shader_output})
        endforeach()
        add_test(NAME VulkanCompute COMMAND RHIComputeTest
            ${CMAKE_CURRENT_BINARY_DIR}/VulkanWrite.spv
            ${CMAKE_CURRENT_BINARY_DIR}/VulkanRead.spv)

        set(frame_allocator_shader ${CMAKE_CURRENT_BINARY_DIR}/VulkanFrameAllocator.spv)
        add_custom_command(OUTPUT ${frame_allocator_shader}
            COMMAND ${RHI_SLANGC} ${shader_options}
                -I ${RK_PATH_ASSETS}
                -o ${frame_allocator_shader} ${CMAKE_CURRENT_SOURCE_DIR}/FrameAllocator.hlsl
            DEPENDS FrameAllocator.hlsl ${RK_PATH_ASSETS}/Shaders/BufferReference.hlsl
            VERBATIM)
        add_test(NAME VulkanFrameAllocator COMMAND RHIFrameAllocatorTest ${frame_allocator_shader})
    endif()
    add_custom_target(RHIComputeShaders DEPENDS ${compute_shaders})
    add_dependencies(RHIComputeTest RHIComputeShaders)
    add_custom_target(RHIFrameAllocatorShaders DEPENDS ${frame_allocator_shader})
    add_dependencies(RHIFrameAllocatorTest RHIFrameAllocatorShaders)
endif()
