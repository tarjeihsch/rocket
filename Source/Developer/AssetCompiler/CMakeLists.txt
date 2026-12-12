cmake_minimum_required(VERSION 3.16)

project(AssetCompiler LANGUAGES CXX)

# The cook and the compilers of Rocket's asset types. RocketAssetCompilationTool runs it as it
# is, and a project that cooks types of its own links it into a compiler program of its own.
add_library(AssetCompiler STATIC)
add_library(Rocket::AssetCompiler ALIAS AssetCompiler)

file(GLOB_RECURSE ASSET_COMPILER_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE ASSET_COMPILER_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE ASSET_COMPILER_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.c
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.cpp
)

target_sources(AssetCompiler PRIVATE
    ${ASSET_COMPILER_PUBLIC_HEADERS}
    ${ASSET_COMPILER_PRIVATE_HEADERS}
    ${ASSET_COMPILER_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${ASSET_COMPILER_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${ASSET_COMPILER_PRIVATE_HEADERS} ${ASSET_COMPILER_PRIVATE_SOURCES})

target_include_directories(AssetCompiler PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/Public PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private)
target_include_directories(AssetCompiler SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../ThirdParty/stb)
target_link_libraries(AssetCompiler
    PUBLIC
        Rocket::Core Rocket::Asset Rocket::Graphics Rocket::UI Rocket::Audio Rocket::VM Rocket::ECS
    PRIVATE
        zstd
)

add_executable(RocketAssetCompilationTool ${CMAKE_CURRENT_LIST_DIR}/Tool/Main.cpp)
target_link_libraries(RocketAssetCompilationTool PRIVATE Rocket::AssetCompiler)

if(ROCKET_BUILD_TESTS)
    add_executable(AssetCompilerTest ${CMAKE_CURRENT_LIST_DIR}/Tests/Main.cpp)
    target_compile_definitions(AssetCompilerTest PRIVATE ASSET_COMPILER_TEST_DIRECTORY="$<TARGET_FILE_DIR:AssetCompilerTest>/AssetCompilerTestOutput")
    target_include_directories(AssetCompilerTest PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Private)
    target_link_libraries(AssetCompilerTest PRIVATE Rocket::AssetCompiler)
    add_test(NAME AssetCompiler COMMAND AssetCompilerTest)
endif()
