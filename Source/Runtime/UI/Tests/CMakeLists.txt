cmake_minimum_required(VERSION 3.24)

add_executable(UIScriptTest UIScriptTests.cpp)
target_link_libraries(UIScriptTest PUBLIC UI VM)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET UIScriptTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Asset,Graphics,UI,VM")
add_test(NAME UI COMMAND UIScriptTest)

# The screen UI drawn without a window, with the shaders and fonts of the Rocket mount, cooked beside it.
if(RK_RHI_VULKAN)
    add_executable(UIHeadlessTest Headless.cpp)
    target_link_libraries(UIHeadlessTest PRIVATE Rocket::UI Rocket::Asset)

    # Apart from UIScriptTest, which removes the Assets folder beside it.
    set_target_properties(UIHeadlessTest PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/Headless)

    # Whole, so the modules the test finds by name are linked.
    set_property(TARGET UIHeadlessTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Platform,RHI,Graphics,Asset,UI")

    rocket_compile_assets(
        TARGET UIHeadlessAssets
        MOUNTS "Rocket=${RK_PATH_ASSETS}"
        OUTPUT_DIR "$<TARGET_FILE_DIR:UIHeadlessTest>/Assets"
        CACHE_DIR "${CMAKE_CURRENT_BINARY_DIR}/AssetCache/$<CONFIG>"
    )

    add_dependencies(UIHeadlessTest UIHeadlessAssets)

    # The console and the stats overlay the UI module runs, from the scripts of the Rocket mount.
    add_executable(UIEngineScriptsTest EngineScripts.cpp)
    target_link_libraries(UIEngineScriptsTest PRIVATE Rocket::UI Rocket::Asset Rocket::VM)
    set_target_properties(UIEngineScriptsTest PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/Headless)
    set_property(TARGET UIEngineScriptsTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Platform,RHI,Graphics,Asset,VM,UI")
    add_dependencies(UIEngineScriptsTest UIHeadlessAssets)

    add_test(NAME UIHeadless COMMAND UIHeadlessTest)
    add_test(NAME UIEngineScripts COMMAND UIEngineScriptsTest)
endif()
