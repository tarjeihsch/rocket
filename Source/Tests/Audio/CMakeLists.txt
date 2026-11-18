add_executable(AudioTest AudioTests.cpp)
target_link_libraries(AudioTest PUBLIC RocketAssetCompiler Audio Asset VM)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET AudioTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Asset,Audio,VM")

add_custom_command(TARGET AudioTest POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:RocketAssetCompiler> $<TARGET_FILE_DIR:AudioTest>
)
