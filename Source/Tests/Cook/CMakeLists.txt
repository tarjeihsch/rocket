add_executable(CookTest CookTests.cpp)
target_link_libraries(CookTest PUBLIC RocketCook Core Asset Graphics VM ECS)
target_compile_definitions(CookTest PRIVATE COOK_TEST_DIRECTORY="$<TARGET_FILE_DIR:CookTest>/CookTestOutput")

add_custom_command(TARGET CookTest POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:RocketCook> $<TARGET_FILE_DIR:CookTest>
)
