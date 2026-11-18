cmake_minimum_required(VERSION 3.16)

project(LuaJIT LANGUAGES C)

# LuaJIT 2.1 at a4c064539ea931274d407e1249b4bb575424a0f4, unmodified in src and dynasm.
# It is built the way src/msvcbuild.bat builds a static library, for Windows x64, which
# is the only target here: minilua runs DynASM over vm_x64.dasc, buildvm is built from
# that and generates the VM object and the headers of the libraries, and the library
# is then the sources of the core and the libraries with the VM object. The generated
# files go to the build directory, not the source tree.
set(LUAJIT_SRC ${CMAKE_CURRENT_LIST_DIR}/src)
set(LUAJIT_DYNASM ${CMAKE_CURRENT_LIST_DIR}/dynasm)
set(LUAJIT_GEN ${CMAKE_CURRENT_BINARY_DIR}/Generated)

# The commit time of the commit above, which genversion.lua embeds in luajit.h as the
# rolling release version. Upstream reads it from git, which the vendored copy lacks.
set(LUAJIT_RELVER 1792588164)

# The order is the one msvcbuild.bat passes to buildvm, which numbers the libraries by it.
set(LUAJIT_LIB_FILES
    lib_base.c lib_math.c lib_bit.c lib_string.c lib_table.c lib_io.c
    lib_os.c lib_package.c lib_debug.c lib_jit.c lib_ffi.c lib_buffer.c
)
set(LUAJIT_LIB_PATHS ${LUAJIT_LIB_FILES})
list(TRANSFORM LUAJIT_LIB_PATHS PREPEND ${LUAJIT_SRC}/)

# Debug and Tests build LuaJIT optimized too, so the /Od and /RTC1 checks that conflict
# with /O2 are not used.
set(CMAKE_C_FLAGS_DEBUG "/Zi /O2")
set(CMAKE_C_FLAGS_TESTS "${CMAKE_C_FLAGS_DEBUG}")
add_compile_definitions(_CRT_SECURE_NO_DEPRECATE)

file(WRITE ${LUAJIT_GEN}/luajit_relver.txt "${LUAJIT_RELVER}\n")

add_executable(minilua ${LUAJIT_SRC}/host/minilua.c)

add_custom_command(
    OUTPUT ${LUAJIT_GEN}/luajit.h
    COMMAND minilua ${LUAJIT_SRC}/host/genversion.lua
        ${LUAJIT_SRC}/luajit_rolling.h ${LUAJIT_GEN}/luajit_relver.txt ${LUAJIT_GEN}/luajit.h
    DEPENDS minilua ${LUAJIT_SRC}/host/genversion.lua ${LUAJIT_SRC}/luajit_rolling.h ${CMAKE_CURRENT_LIST_FILE}
    VERBATIM
)

add_custom_command(
    OUTPUT ${LUAJIT_GEN}/buildvm_arch.h
    COMMAND minilua ${LUAJIT_DYNASM}/dynasm.lua -LN -D WIN -D JIT -D FFI -D ENDIAN_LE -D FPU -D P64
        -o ${LUAJIT_GEN}/buildvm_arch.h vm_x64.dasc
    DEPENDS minilua ${LUAJIT_DYNASM}/dynasm.lua ${LUAJIT_DYNASM}/dasm_x86.lua ${LUAJIT_SRC}/vm_x64.dasc
    WORKING_DIRECTORY ${LUAJIT_SRC}
    VERBATIM
)

file(GLOB LUAJIT_HOST_SOURCES ${LUAJIT_SRC}/host/buildvm*.c)

add_executable(buildvm ${LUAJIT_HOST_SOURCES} ${LUAJIT_GEN}/buildvm_arch.h ${LUAJIT_GEN}/luajit.h)

target_include_directories(buildvm PRIVATE ${LUAJIT_SRC} ${LUAJIT_DYNASM} ${LUAJIT_GEN})

add_custom_command(
    OUTPUT ${LUAJIT_GEN}/lj_vm.obj
    COMMAND buildvm -m peobj -o ${LUAJIT_GEN}/lj_vm.obj
    DEPENDS buildvm
    WORKING_DIRECTORY ${LUAJIT_SRC}
    VERBATIM
)

set(LUAJIT_GENERATED "")

foreach(LUAJIT_MODE IN ITEMS bcdef ffdef libdef recdef)
    add_custom_command(
        OUTPUT ${LUAJIT_GEN}/lj_${LUAJIT_MODE}.h
        COMMAND buildvm -m ${LUAJIT_MODE} -o ${LUAJIT_GEN}/lj_${LUAJIT_MODE}.h ${LUAJIT_LIB_FILES}
        DEPENDS buildvm ${LUAJIT_LIB_PATHS}
        WORKING_DIRECTORY ${LUAJIT_SRC}
        VERBATIM
    )

    list(APPEND LUAJIT_GENERATED ${LUAJIT_GEN}/lj_${LUAJIT_MODE}.h)
endforeach()

add_custom_command(
    OUTPUT ${LUAJIT_GEN}/lj_folddef.h
    COMMAND buildvm -m folddef -o ${LUAJIT_GEN}/lj_folddef.h lj_opt_fold.c
    DEPENDS buildvm ${LUAJIT_SRC}/lj_opt_fold.c
    WORKING_DIRECTORY ${LUAJIT_SRC}
    VERBATIM
)

list(APPEND LUAJIT_GENERATED ${LUAJIT_GEN}/lj_folddef.h)

file(GLOB LUAJIT_SOURCES ${LUAJIT_SRC}/lj_*.c ${LUAJIT_SRC}/lib_*.c)

set_source_files_properties(${LUAJIT_GEN}/lj_vm.obj PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_library(luajit STATIC ${LUAJIT_SOURCES} ${LUAJIT_GENERATED} ${LUAJIT_GEN}/luajit.h ${LUAJIT_GEN}/lj_vm.obj)

target_include_directories(luajit
    PUBLIC
        $<BUILD_INTERFACE:${LUAJIT_SRC}>
        $<BUILD_INTERFACE:${LUAJIT_GEN}>
)

set_target_properties(luajit minilua buildvm PROPERTIES FOLDER "ThirdParty/luajit")
