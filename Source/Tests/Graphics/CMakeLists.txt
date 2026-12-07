add_executable(GraphicsTest GraphicsTests.cpp)
target_link_libraries(GraphicsTest PUBLIC Graphics)
target_include_directories(GraphicsTest PRIVATE ${RK_PATH_SOURCE}/Runtime/Graphics/Private)
