# Fails when a client of Graphics reaches the RHI itself: the clients record through Graphics'
# primitives and commands, and use the RHI's value types only.
# cmake -DROOTS=<dir>;<dir> -P Boundary.cmake

set(FORBIDDEN
    "RHI::Get[A-Za-z]*\\("
    "GetCommandList\\("
    "GPUCommandList"
    "RHI::GPU(Buffer|Texture|Sampler|Shader|GraphicsPipeline|ComputePipeline|Semaphore|Queue|CommandAllocator|Fence)[^A-Za-z]"
)

set(VIOLATIONS "")

foreach(ROOT IN LISTS ROOTS)
    file(GLOB_RECURSE FILES "${ROOT}/*.h" "${ROOT}/*.hpp" "${ROOT}/*.cpp")

    foreach(FILE IN LISTS FILES)
        file(STRINGS "${FILE}" LINES)
        set(NUMBER 0)

        foreach(LINE IN LISTS LINES)
            math(EXPR NUMBER "${NUMBER} + 1")

            foreach(PATTERN IN LISTS FORBIDDEN)
                if(LINE MATCHES "${PATTERN}")
                    string(APPEND VIOLATIONS "${FILE}:${NUMBER}: ${LINE}\n")
                endif()
            endforeach()
        endforeach()
    endforeach()
endforeach()

if(VIOLATIONS)
    message(FATAL_ERROR "These reach the RHI past Graphics:\n${VIOLATIONS}")
endif()
