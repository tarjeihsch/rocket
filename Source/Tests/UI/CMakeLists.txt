add_executable(UIScriptTest UIScriptTests.cpp)
target_link_libraries(UIScriptTest PUBLIC UI VM)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET UIScriptTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Asset,Graphics,UI,VM")

# The screen UI drawn without a window, with the shaders and fonts of the Rocket mount, cooked beside it.
if(ROCKET_ENABLE_VULKAN)
    add_executable(UIHeadlessTest Headless.cpp)
    target_link_libraries(UIHeadlessTest PRIVATE Rocket::UI Rocket::Asset)

    # Apart from UIScriptTest, which removes the Assets folder beside it.
    set_target_properties(UIHeadlessTest PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/Headless)

    # Whole, so the modules the test finds by name are linked.
    set_property(TARGET UIHeadlessTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Platform,RHI,Graphics,Asset,UI")

    if(TARGET RocketAssetCompilationTool)
        rocket_compile_assets(
            TARGET UIHeadlessAssets
            MOUNTS "Rocket=${RK_PATH_ASSETS}"
            OUTPUT_DIR "$<TARGET_FILE_DIR:UIHeadlessTest>/Assets"
            CACHE_DIR "${CMAKE_CURRENT_BINARY_DIR}/AssetCache/$<CONFIG>"
        )

        add_dependencies(UIHeadlessTest UIHeadlessAssets)
    endif()

    # The console and the stats overlay the UI module runs, from the scripts of the Rocket mount.
    add_executable(UIEngineScriptsTest EngineScripts.cpp)
    target_link_libraries(UIEngineScriptsTest PRIVATE Rocket::UI Rocket::Asset Rocket::VM)
    set_target_properties(UIEngineScriptsTest PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/Headless)
    set_property(TARGET UIEngineScriptsTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Platform,RHI,Graphics,Asset,VM,UI")
    if(TARGET UIHeadlessAssets)
        add_dependencies(UIEngineScriptsTest UIHeadlessAssets)
    endif()
endif()
