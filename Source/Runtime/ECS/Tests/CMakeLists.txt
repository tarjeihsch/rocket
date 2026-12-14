cmake_minimum_required(VERSION 3.24)

add_executable(ECSTest ECSTests.cpp)
target_link_libraries(ECSTest PUBLIC ECS)

add_executable(ECSNetTest ECSNetTests.cpp)
target_link_libraries(ECSNetTest PUBLIC ECS)

# Run by hand for its table of timings. ctest runs it with --check, which only checks that no
# loop on a fixed buffer allocates.
add_executable(ArchiveBench ArchiveBench.cpp)
target_link_libraries(ArchiveBench PUBLIC ECS)

add_executable(ECSScriptTest ECSScriptTests.cpp)
target_link_libraries(ECSScriptTest PUBLIC ECS Rocket::VM)

# Whole, so the modules the tests find by name are linked.
set_property(TARGET ECSTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,ECS")
set_property(TARGET ECSScriptTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Asset,VM,ECS")
add_test(NAME ECS COMMAND ECSTest)
add_test(NAME ECSNet COMMAND ECSNetTest)
add_test(NAME ArchiveBench COMMAND ArchiveBench --check)
set_tests_properties(ArchiveBench PROPERTIES LABELS bench)
add_test(NAME ECSScript COMMAND ECSScriptTest)
