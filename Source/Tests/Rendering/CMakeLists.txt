add_executable(RenderingTest RenderingTests.cpp)
target_link_libraries(RenderingTest PRIVATE Rocket::Rendering)
target_include_directories(RenderingTest PRIVATE ${RK_PATH_SOURCE}/Runtime/Rendering/Private)

# The renderer without a window, drawing with the shaders of the Rocket mount, cooked beside it.
if(ROCKET_ENABLE_VULKAN)
    add_executable(RenderingHeadlessTest Headless.cpp)
    target_link_libraries(RenderingHeadlessTest PRIVATE Rocket::Rendering Rocket::Asset Rocket::Platform)
    target_include_directories(RenderingHeadlessTest PRIVATE ${RK_PATH_SOURCE}/Runtime/Rendering/Private)

    # Whole, so the modules the test finds by name are linked.
    set_property(TARGET RenderingHeadlessTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Platform,RHI,Graphics,Asset,Rendering")

    rocket_compile_assets(
        TARGET RenderingHeadlessAssets
        MOUNTS "Rocket=${RK_PATH_ASSETS}" "RenderingTests=${CMAKE_CURRENT_SOURCE_DIR}/Assets"
        OUTPUT_DIR "$<TARGET_FILE_DIR:RenderingHeadlessTest>/Assets"
        CACHE_DIR "${CMAKE_CURRENT_BINARY_DIR}/AssetCache/$<CONFIG>"
    )

    add_dependencies(RenderingHeadlessTest RenderingHeadlessAssets)
endif()
