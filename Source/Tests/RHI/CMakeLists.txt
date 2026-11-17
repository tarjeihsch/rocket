cmake_minimum_required(VERSION 3.23)

# Also buildable independently, before changing the RHI contract.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(RHINativePointerTests LANGUAGES CXX)
endif()

enable_testing()
# The shader compiler Rocket ships.
set(RHI_DXC ${CMAKE_CURRENT_SOURCE_DIR}/../../../Binaries/ThirdParty/dxc.exe)
find_program(RHI_SLANGC slangc)

add_test(NAME VulkanShaderBufferPointers
    COMMAND ${RHI_DXC} -T cs_6_6 -E main -spirv
        -fspv-target-env=vulkan1.3
        -Fo ${CMAKE_CURRENT_BINARY_DIR}/ShaderBufferPointers.spv
        ${CMAKE_CURRENT_SOURCE_DIR}/ShaderBufferPointers.hlsl)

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
    add_executable(RHIUserBufferTest UserBuffer.cpp)
    target_link_libraries(RHIUserBufferTest PRIVATE Rocket::Graphics)

    foreach(backend IN ITEMS Vulkan D3D12)
        if((backend STREQUAL "Vulkan" AND NOT ROCKET_ENABLE_VULKAN) OR
           (backend STREQUAL "D3D12" AND NOT ROCKET_ENABLE_D3D12))
            continue()
        endif()
        set(shader_options)
        set(shader_extension dxil)
        if(backend STREQUAL "Vulkan")
            set(shader_options -spirv -fspv-target-env=vulkan1.3)
            set(shader_extension spv)
        endif()
        foreach(shader IN ITEMS Write Read)
            set(shader_definitions)
            if(shader STREQUAL "Read")
                set(shader_definitions -DRHI_READ_TEXTURE=1)
            endif()
            set(shader_output ${CMAKE_CURRENT_BINARY_DIR}/${backend}${shader}.${shader_extension})
            add_custom_command(OUTPUT ${shader_output}
                COMMAND ${RHI_DXC} -T cs_6_6 -E CSMain ${shader_options} ${shader_definitions}
                    -I ${CMAKE_CURRENT_SOURCE_DIR}/../../Runtime/RHI/Public
                    -Fo ${shader_output} ${CMAKE_CURRENT_SOURCE_DIR}/Compute.hlsl
                DEPENDS Compute.hlsl ../../Runtime/RHI/Public/Shaders/Bindings.h
                VERBATIM)
            list(APPEND compute_shaders ${shader_output})
        endforeach()
        add_test(NAME ${backend}Compute COMMAND RHIComputeTest ${backend}
            ${CMAKE_CURRENT_BINARY_DIR}/${backend}Write.${shader_extension}
            ${CMAKE_CURRENT_BINARY_DIR}/${backend}Read.${shader_extension})

        set(user_buffer_shader ${CMAKE_CURRENT_BINARY_DIR}/${backend}UserBuffer.${shader_extension})
        add_custom_command(OUTPUT ${user_buffer_shader}
            COMMAND ${RHI_DXC} -T cs_6_6 -E CSMain ${shader_options}
                -I ${CMAKE_CURRENT_SOURCE_DIR}/../../Runtime/Graphics/Public
                -I ${CMAKE_CURRENT_SOURCE_DIR}/../../Runtime/RHI/Public
                -Fo ${user_buffer_shader} ${CMAKE_CURRENT_SOURCE_DIR}/UserBuffer.hlsl
            DEPENDS UserBuffer.hlsl ../../Runtime/Graphics/Public/Shaders/BufferReference.hlsl
                ../../Runtime/RHI/Public/Shaders/Bindings.h
            VERBATIM)
        list(APPEND user_buffer_shaders ${user_buffer_shader})
        add_test(NAME ${backend}UserBuffer COMMAND RHIUserBufferTest ${backend} ${user_buffer_shader})
        if(backend STREQUAL "D3D12")
            add_test(NAME D3D12UserBufferShader
                COMMAND ${CMAKE_COMMAND} -DDXC=${RHI_DXC} -DSHADER=${user_buffer_shader}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/VerifyUserBufferShader.cmake)
        endif()
    endforeach()
    add_custom_target(RHIComputeShaders DEPENDS ${compute_shaders})
    add_dependencies(RHIComputeTest RHIComputeShaders)
    add_custom_target(RHIUserBufferShaders DEPENDS ${user_buffer_shaders})
    add_dependencies(RHIUserBufferTest RHIUserBufferShaders)
endif()
