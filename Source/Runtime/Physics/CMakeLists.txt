cmake_minimum_required(VERSION 3.16)

project(Physics LANGUAGES C CXX)

add_library(Physics STATIC)
add_library(Rocket::Physics ALIAS Physics)

file(GLOB_RECURSE PHYSICS_PUBLIC_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Public/*.hpp
)

file(GLOB_RECURSE PHYSICS_PRIVATE_HEADERS
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.h
    ${CMAKE_CURRENT_LIST_DIR}/Private/*.hpp
)

file(GLOB_RECURSE PHYSICS_PRIVATE_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/*.c
    ${CMAKE_CURRENT_LIST_DIR}/*.cpp
)

# Box3D is compiled straight into this module. Only its library sources and
# headers are used, not the vendored CMake project with its samples and tests.
set(BOX3D_DIR ${CMAKE_CURRENT_LIST_DIR}/../../ThirdParty/box3d)

file(GLOB BOX3D_SOURCES ${BOX3D_DIR}/src/*.c)
file(GLOB BOX3D_HEADERS
    ${BOX3D_DIR}/src/*.h
    ${BOX3D_DIR}/src/*.inl
    ${BOX3D_DIR}/include/box3d/*.h
)

target_sources(Physics PRIVATE 
    ${PHYSICS_PUBLIC_HEADERS}
    ${PHYSICS_PRIVATE_HEADERS}
    ${PHYSICS_PRIVATE_SOURCES}
    ${BOX3D_SOURCES}
    ${BOX3D_HEADERS}
)

source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Public"  PREFIX "Public"  FILES ${PHYSICS_PUBLIC_HEADERS})
source_group(TREE "${CMAKE_CURRENT_SOURCE_DIR}/Private" PREFIX "Private" FILES ${PHYSICS_PRIVATE_HEADERS} ${PHYSICS_PRIVATE_SOURCES})
source_group(TREE "${BOX3D_DIR}" PREFIX "box3d" FILES ${BOX3D_SOURCES} ${BOX3D_HEADERS})

target_include_directories(Physics
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Public>
        $<INSTALL_INTERFACE:include/Physics>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Private
        ${BOX3D_DIR}/include
        ${BOX3D_DIR}/src
)

# Box3D uses C17 for _Static_assert and anonymous unions.
set_target_properties(Physics PROPERTIES
    C_STANDARD 17
    C_STANDARD_REQUIRED YES
    C_EXTENSIONS YES
    POSITION_INDEPENDENT_CODE ON
)

# The AVX2 kernels are picked at runtime, but MSVC has to compile wide8.c with AVX2 enabled.
if (MSVC AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" AND CMAKE_C_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|X86)$")
    set_source_files_properties(${BOX3D_DIR}/src/wide8.c PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
endif()

# Disable floating point contraction so the simulation stays deterministic across compilers.
if (CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    if (CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
        set_source_files_properties(${BOX3D_SOURCES} PROPERTIES COMPILE_OPTIONS "/clang:-ffp-contract=off")
    else()
        set_source_files_properties(${BOX3D_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
    endif()
endif()

target_compile_definitions(Physics PRIVATE "$<$<CONFIG:RELWITHDEBINFO>:B3_ENABLE_ASSERT>")

target_link_libraries(Physics
    PUBLIC
        Rocket::Core
        Rocket::Platform
        Rocket::RHI
)
