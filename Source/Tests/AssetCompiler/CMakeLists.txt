add_executable(AssetCompilerTest AssetCompilerTests.cpp)
target_link_libraries(AssetCompilerTest PUBLIC RocketAssetCompiler Core Asset Graphics Audio VM ECS)
target_compile_definitions(AssetCompilerTest PRIVATE ASSET_COMPILER_TEST_DIRECTORY="$<TARGET_FILE_DIR:AssetCompilerTest>/AssetCompilerTestOutput")

add_custom_command(TARGET AssetCompilerTest POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:RocketAssetCompiler> $<TARGET_FILE_DIR:AssetCompilerTest>
)
