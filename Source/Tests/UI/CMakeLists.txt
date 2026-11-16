add_executable(UIScriptTest UIScriptTests.cpp)
target_link_libraries(UIScriptTest PUBLIC Graphics VM)

# Whole, so the modules the test finds by name are linked.
set_property(TARGET UIScriptTest PROPERTY LINK_LIBRARY_OVERRIDE "WHOLE_ARCHIVE,Core,Asset,Graphics,VM")
