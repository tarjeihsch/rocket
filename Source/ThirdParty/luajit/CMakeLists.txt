cmake_minimum_required(VERSION 3.16)

if(RK_PLATFORM_LINUX)
    project(LuaJIT LANGUAGES C ASM)
else()
    project(LuaJIT LANGUAGES C)
endif()

# LuaJIT 2.1 at a4c064539ea931274d407e1249b4bb575424a0f4, unmodified in src and dynasm.
# It is built as a static library for x64, as src/msvcbuild.bat builds it on Windows and
# src/Makefile on Linux: minilua runs DynASM over vm_x64.dasc, buildvm is built from that
# and generates the VM (an object on Windows, assembly on Linux) and the headers of the
# libraries, and the library is then the sources of the core and the libraries with the
# VM. The generated files go to the build directory, not the source tree.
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

# Debug builds LuaJIT optimized too, as its own builds do.
if(RK_PLATFORM_WINDOWS)
    set(LUAJIT_DASM_FLAGS -D WIN -D JIT -D FFI -D ENDIAN_LE -D FPU -D P64)
    set(LUAJIT_VM_MODE peobj)
    set(LUAJIT_VM ${LUAJIT_GEN}/lj_vm.obj)

    # The /Od and /RTC1 checks conflict with /O2.
    set(CMAKE_C_FLAGS_DEBUG "/Zi /O2")
    add_compile_definitions(_CRT_SECURE_NO_DEPRECATE)
elseif(RK_PLATFORM_LINUX)
    set(LUAJIT_DASM_FLAGS -D JIT -D FFI -D ENDIAN_LE -D FPU -D P64)
    set(LUAJIT_VM_MODE elfasm)
    set(LUAJIT_VM ${LUAJIT_GEN}/lj_vm.S)

    # The flags src/Makefile gives, with errors unwound through C++ frames by the system's
    # unwinder, as on Windows. Scoped to C so Clang does not warn when assembling lj_vm.S.
    set(CMAKE_C_FLAGS_DEBUG "-g -O2")
    add_compile_definitions(_FILE_OFFSET_BITS=64 _LARGEFILE_SOURCE LUAJIT_UNWIND_EXTERNAL)
    add_compile_options(
        $<$<COMPILE_LANGUAGE:C>:-U_FORTIFY_SOURCE>
        $<$<COMPILE_LANGUAGE:C>:-fno-stack-protector>
        $<$<COMPILE_LANGUAGE:C>:-funwind-tables>
    )
endif()

file(WRITE ${LUAJIT_GEN}/luajit_relver.txt "${LUAJIT_RELVER}\n")

add_executable(minilua ${LUAJIT_SRC}/host/minilua.c)

if(RK_PLATFORM_LINUX)
    target_link_libraries(minilua PRIVATE m)
endif()

add_custom_command(
    OUTPUT ${LUAJIT_GEN}/luajit.h
    COMMAND minilua ${LUAJIT_SRC}/host/genversion.lua
        ${LUAJIT_SRC}/luajit_rolling.h ${LUAJIT_GEN}/luajit_relver.txt ${LUAJIT_GEN}/luajit.h
    DEPENDS minilua ${LUAJIT_SRC}/host/genversion.lua ${LUAJIT_SRC}/luajit_rolling.h ${CMAKE_CURRENT_LIST_FILE}
    VERBATIM
)

add_custom_command(
    OUTPUT ${LUAJIT_GEN}/buildvm_arch.h
    COMMAND minilua ${LUAJIT_DYNASM}/dynasm.lua -LN ${LUAJIT_DASM_FLAGS}
        -o ${LUAJIT_GEN}/buildvm_arch.h vm_x64.dasc
    DEPENDS minilua ${LUAJIT_DYNASM}/dynasm.lua ${LUAJIT_DYNASM}/dasm_x86.lua ${LUAJIT_SRC}/vm_x64.dasc
    WORKING_DIRECTORY ${LUAJIT_SRC}
    VERBATIM
)

file(GLOB LUAJIT_HOST_SOURCES ${LUAJIT_SRC}/host/buildvm*.c)

add_executable(buildvm ${LUAJIT_HOST_SOURCES} ${LUAJIT_GEN}/buildvm_arch.h ${LUAJIT_GEN}/luajit.h)

target_include_directories(buildvm PRIVATE ${LUAJIT_SRC} ${LUAJIT_DYNASM} ${LUAJIT_GEN})

add_custom_command(
    OUTPUT ${LUAJIT_VM}
    COMMAND buildvm -m ${LUAJIT_VM_MODE} -o ${LUAJIT_VM}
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

if(RK_PLATFORM_WINDOWS)
    set_source_files_properties(${LUAJIT_VM} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
endif()

add_library(luajit STATIC ${LUAJIT_SOURCES} ${LUAJIT_GENERATED} ${LUAJIT_GEN}/luajit.h ${LUAJIT_VM})

if(RK_PLATFORM_LINUX)
    target_link_libraries(luajit PUBLIC m dl)
endif()

target_include_directories(luajit
    PUBLIC
        $<BUILD_INTERFACE:${LUAJIT_SRC}>
        $<BUILD_INTERFACE:${LUAJIT_GEN}>
)

set_target_properties(luajit minilua buildvm PROPERTIES FOLDER "ThirdParty/luajit")
