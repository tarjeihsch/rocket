add_subdirectory(RHI)

add_subdirectory(Core)
add_test(NAME Core COMMAND CoreTest)

add_subdirectory(Graphics)
add_test(NAME Graphics COMMAND GraphicsTest)

add_subdirectory(VM)
add_test(NAME VM COMMAND VMTest)

add_subdirectory(ECS)
add_test(NAME ECS COMMAND ECSTest)
add_test(NAME ECSScript COMMAND ECSScriptTest)

add_subdirectory(Platform)
add_test(NAME Platform COMMAND PlatformTest)

add_subdirectory(UI)
add_test(NAME UI COMMAND UIScriptTest)

add_subdirectory(AssetCompiler)
add_test(NAME AssetCompiler COMMAND AssetCompilerTest)

add_subdirectory(Audio)
add_test(NAME Audio COMMAND AudioTest)

add_subdirectory(ProjectCreation)
add_test(NAME ProjectCreation COMMAND ProjectCreationTest)

add_custom_target(Tests)
add_dependencies(Tests RHIBackendTest RHIComputeTest RHIUserBufferTest CoreTest GraphicsTest VMTest ECSTest ECSScriptTest PlatformTest UIScriptTest AssetCompilerTest AudioTest ProjectCreationTest)
if(ROCKET_ENABLE_VULKAN)
    add_dependencies(Tests RHIHeadlessTest)
endif()
