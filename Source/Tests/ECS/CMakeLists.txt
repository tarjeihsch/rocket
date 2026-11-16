add_executable(ECSTest ECSTests.cpp)
target_link_libraries(ECSTest PUBLIC ECS)

add_executable(ECSScriptTest ECSScriptTests.cpp)
target_link_libraries(ECSScriptTest PUBLIC ECS Rocket::VM)

# Whole, so the modules the tests find by name are linked.
set_property(TARGET ECSTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,ECS")
set_property(TARGET ECSScriptTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Asset,VM,ECS")
