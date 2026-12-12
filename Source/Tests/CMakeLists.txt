add_subdirectory(RHI)

add_subdirectory(Core)
add_test(NAME Core COMMAND CoreTest)

add_subdirectory(Graphics)
add_test(NAME GraphicsBoundary COMMAND ${CMAKE_COMMAND} "-DROOTS=${RK_PATH_SOURCE}/Runtime/UI" -P ${CMAKE_CURRENT_SOURCE_DIR}/Graphics/Boundary.cmake)

add_subdirectory(VM)
add_test(NAME VM COMMAND VMTest)

add_subdirectory(ECS)
add_test(NAME ECS COMMAND ECSTest)
add_test(NAME ECSScript COMMAND ECSScriptTest)

add_subdirectory(Platform)
add_test(NAME Platform COMMAND PlatformTest)

add_subdirectory(UI)
add_test(NAME UI COMMAND UIScriptTest)
if(ROCKET_ENABLE_VULKAN)
    add_test(NAME UIHeadless COMMAND UIHeadlessTest)
    add_test(NAME UIEngineScripts COMMAND UIEngineScriptsTest)
endif()

add_subdirectory(Audio)
add_test(NAME Audio COMMAND AudioTest)

add_custom_target(Tests)
add_dependencies(Tests RHIBackendTest RHIComputeTest CoreTest GraphicsTest VMTest ECSTest ECSScriptTest PlatformTest UIScriptTest AudioTest ProjectCreationTest AssetCompilerTest)
if(ROCKET_ENABLE_VULKAN)
    add_dependencies(Tests UIHeadlessTest UIEngineScriptsTest)
endif()
