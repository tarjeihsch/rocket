add_executable(ProjectCreationTest ProjectCreationTests.cpp)
target_link_libraries(ProjectCreationTest PRIVATE ProjectCreation)
target_compile_definitions(ProjectCreationTest PRIVATE
    ROCKET_TEMPLATES="${Rocket_SOURCE_DIR}/Templates"
    PROJECT_CREATION_TEST_DIRECTORY="$<TARGET_FILE_DIR:ProjectCreationTest>/ProjectCreationTestOutput"
)
