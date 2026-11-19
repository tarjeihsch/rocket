cmake_minimum_required(VERSION 3.16)

project(zstd LANGUAGES C)

# zstd 1.5.7, unmodified in lib. Only the compression and decompression sources are
# vendored, without the dictionary builder, legacy formats or the x64 assembly of the
# Huffman decoder, which only GCC and Clang can build.
set(ZSTD_LIB ${CMAKE_CURRENT_LIST_DIR}/lib)

file(GLOB ZSTD_SOURCES
    ${ZSTD_LIB}/common/*.c
    ${ZSTD_LIB}/compress/*.c
    ${ZSTD_LIB}/decompress/*.c
)

add_library(zstd STATIC ${ZSTD_SOURCES})

target_compile_definitions(zstd PRIVATE ZSTD_DISABLE_ASM)

target_include_directories(zstd
    PUBLIC
        $<BUILD_INTERFACE:${ZSTD_LIB}>
)

set_target_properties(zstd PROPERTIES FOLDER "ThirdParty/zstd")
