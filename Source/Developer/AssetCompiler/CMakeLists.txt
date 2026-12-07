cmake_minimum_required(VERSION 3.16)

project(AssetCompiler LANGUAGES CXX)

add_executable(RocketAssetCompilationTool)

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

target_sources(RocketAssetCompilationTool PRIVATE
    ${ASSET_COMPILER_PUBLIC_HEADERS}
    ${ASSET_COMPILER_PRIVATE_HEADERS}
    ${ASSET_COMPILER_PRIVATE_SOURCES}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${ASSET_COMPILER_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${ASSET_COMPILER_PRIVATE_HEADERS} ${ASSET_COMPILER_PRIVATE_SOURCES})

set(ASSET_COMPILER_TARGETS RocketAssetCompilationTool)

if(ROCKET_BUILD_TESTS)
    set(ASSET_COMPILER_TEST_SOURCES ${ASSET_COMPILER_PRIVATE_SOURCES})
    list(REMOVE_ITEM ASSET_COMPILER_TEST_SOURCES ${CMAKE_CURRENT_LIST_DIR}/Private/Main.cpp)

    add_executable(AssetCompilerTest ${CMAKE_CURRENT_LIST_DIR}/Tests/Main.cpp ${ASSET_COMPILER_TEST_SOURCES})
    target_compile_definitions(AssetCompilerTest PRIVATE ASSET_COMPILER_TEST_DIRECTORY="$<TARGET_FILE_DIR:AssetCompilerTest>/AssetCompilerTestOutput")
    add_test(NAME AssetCompiler COMMAND AssetCompilerTest)

    list(APPEND ASSET_COMPILER_TARGETS AssetCompilerTest)
endif()

foreach(target IN LISTS ASSET_COMPILER_TARGETS)
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/Public ${CMAKE_CURRENT_SOURCE_DIR}/Private)
    target_include_directories(${target} SYSTEM PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../ThirdParty/stb)
    target_link_libraries(${target} PRIVATE Rocket::Core Rocket::Asset Rocket::Graphics Rocket::Rendering Rocket::UI Rocket::Audio Rocket::VM Rocket::ECS zstd)
endforeach()
