cmake_minimum_required(VERSION 3.24)

# Graphics without a window, through Vulkan, as the editor runs it.
add_executable(GraphicsTest GraphicsTests.cpp)
target_link_libraries(GraphicsTest PRIVATE Rocket::Graphics Rocket::Platform)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET GraphicsTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Platform,RHI,Graphics")

add_test(NAME GraphicsBoundary COMMAND ${CMAKE_COMMAND} "-DROOTS=${RK_PATH_SOURCE}/Runtime/UI" -P ${CMAKE_CURRENT_SOURCE_DIR}/Boundary.cmake)

if(RK_RHI_VULKAN)
    set(graphics_slangc ${RK_PATH_BINARIES}/ThirdParty/slangc.exe)
    set(graphics_shader_common -target spirv -profile spirv_1_5 -fvk-use-entrypoint-name -I ${RK_PATH_ASSETS}/Shaders -fvk-t-shift 0 0 -fvk-u-shift 1 0 -fvk-s-shift 2 0)

    set(ui_vert_shader ${CMAKE_CURRENT_BINARY_DIR}/UIVert.spv)
    set(ui_frag_shader ${CMAKE_CURRENT_BINARY_DIR}/UIFrag.spv)
    set(scale_shader ${CMAKE_CURRENT_BINARY_DIR}/Scale.spv)
    set(layout_shader ${CMAKE_CURRENT_BINARY_DIR}/Layout.spv)
    set(matrix_shader ${CMAKE_CURRENT_BINARY_DIR}/Matrix.spv)
    set(row_major_shader ${CMAKE_CURRENT_BINARY_DIR}/MatrixRowMajor.spv)

    add_custom_command(OUTPUT ${ui_vert_shader}
        COMMAND ${graphics_slangc} ${graphics_shader_common} -stage vertex -entry VSMain
            -o ${ui_vert_shader} ${RK_PATH_ASSETS}/Shaders/UI/UI.vert.hlsl
        DEPENDS ${RK_PATH_ASSETS}/Shaders/UI/UI.vert.hlsl ${RK_PATH_ASSETS}/Shaders/UI/UI.hlsl ${RK_PATH_ASSETS}/Shaders/TextureReference.hlsl
        VERBATIM)
    add_custom_command(OUTPUT ${ui_frag_shader}
        COMMAND ${graphics_slangc} ${graphics_shader_common} -stage fragment -entry PSMain
            -o ${ui_frag_shader} ${RK_PATH_ASSETS}/Shaders/UI/UI.frag.hlsl
        DEPENDS ${RK_PATH_ASSETS}/Shaders/UI/UI.frag.hlsl ${RK_PATH_ASSETS}/Shaders/UI/UI.hlsl ${RK_PATH_ASSETS}/Shaders/TextureReference.hlsl
        VERBATIM)
    add_custom_command(OUTPUT ${scale_shader}
        COMMAND ${graphics_slangc} ${graphics_shader_common} -stage compute -entry CSMain
            -o ${scale_shader} ${CMAKE_CURRENT_SOURCE_DIR}/Scale.hlsl
        DEPENDS Scale.hlsl
        VERBATIM)
    add_custom_command(OUTPUT ${layout_shader}
        COMMAND ${graphics_slangc} ${graphics_shader_common} -stage compute -entry CSMain
            -o ${layout_shader} ${CMAKE_CURRENT_SOURCE_DIR}/Layout.hlsl
        DEPENDS Layout.hlsl ${RK_PATH_ASSETS}/Shaders/TextureReference.hlsl
        VERBATIM)
    add_custom_command(OUTPUT ${matrix_shader}
        COMMAND ${graphics_slangc} ${graphics_shader_common} -stage compute -entry CSMain
            -o ${matrix_shader} ${CMAKE_CURRENT_SOURCE_DIR}/Matrix.hlsl
        DEPENDS Matrix.hlsl
        VERBATIM)
    add_custom_command(OUTPUT ${row_major_shader}
        COMMAND ${graphics_slangc} ${graphics_shader_common} -DMATRIX_ROW_MAJOR -stage compute -entry CSMain
            -o ${row_major_shader} ${CMAKE_CURRENT_SOURCE_DIR}/Matrix.hlsl
        DEPENDS Matrix.hlsl
        VERBATIM)

    add_custom_target(GraphicsTestShaders DEPENDS ${ui_vert_shader} ${ui_frag_shader} ${scale_shader} ${layout_shader} ${matrix_shader} ${row_major_shader})
    add_dependencies(GraphicsTest GraphicsTestShaders)

    add_test(NAME Graphics COMMAND GraphicsTest ${ui_vert_shader} ${ui_frag_shader} ${scale_shader} ${layout_shader} ${matrix_shader} ${row_major_shader})
endif()
