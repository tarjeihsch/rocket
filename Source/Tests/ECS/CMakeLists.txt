add_executable(ECSTest ECSTests.cpp)
target_link_libraries(ECSTest PUBLIC ECS)

add_executable(ECSScriptTest ECSScriptTests.cpp)
target_link_libraries(ECSScriptTest PUBLIC ECS Rocket::VM)
