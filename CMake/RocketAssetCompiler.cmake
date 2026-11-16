function(rocket_compile_assets)
    cmake_parse_arguments(ARG "" "TARGET;SOURCE_DIR;OUTPUT_DIR;CACHE_DIR;PLATFORM;SCHEMA_TARGET;SESSION_FILE" "PLUGIN_DIRS" ${ARGN})

    get_filename_component(ROCKET_PREFIX "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    if(NOT ARG_PLATFORM)
        set(ARG_PLATFORM "Windows-Vulkan-Development")
    endif()

    set(COMPILER_ARGUMENTS
        --source "${ARG_SOURCE_DIR}"
        --output "${ARG_OUTPUT_DIR}"
        --cache "${ARG_CACHE_DIR}"
        --target "${ARG_PLATFORM}"
    )
    set(COMPILER_DEPENDS "")
    set(SCHEMA_FILE "")

    if(ARG_SCHEMA_TARGET)
        set(SCHEMA_FILE "${ARG_CACHE_DIR}/Components.schema")

        add_custom_command(
            OUTPUT "${SCHEMA_FILE}"
            COMMAND $<TARGET_FILE:${ARG_SCHEMA_TARGET}> -export_schema "${SCHEMA_FILE}"
            DEPENDS ${ARG_SCHEMA_TARGET}
            COMMENT "Exporting the component schema"
            VERBATIM
        )

        list(APPEND COMPILER_ARGUMENTS --schema "${SCHEMA_FILE}")
        list(APPEND COMPILER_DEPENDS "${SCHEMA_FILE}")
    endif()

    foreach(PLUGIN_DIR IN LISTS ARG_PLUGIN_DIRS)
        list(APPEND COMPILER_ARGUMENTS --plugin-dir "${PLUGIN_DIR}")
    endforeach()

    if(ARG_SESSION_FILE)
        set(SESSION_CONTENT "${Python3_EXECUTABLE}\n${ROCKET_PREFIX}/python\n${ARG_SOURCE_DIR}\n${ARG_OUTPUT_DIR}\n${ARG_CACHE_DIR}\n${ARG_PLATFORM}\n${SCHEMA_FILE}\n")

        foreach(PLUGIN_DIR IN LISTS ARG_PLUGIN_DIRS)
            string(APPEND SESSION_CONTENT "${PLUGIN_DIR}\n")
        endforeach()

        file(GENERATE OUTPUT "${ARG_SESSION_FILE}" CONTENT "${SESSION_CONTENT}")
    endif()

    file(GLOB_RECURSE ASSET_SOURCES "${ARG_SOURCE_DIR}/*")

    add_custom_target(${ARG_TARGET} ALL
        COMMAND ${CMAKE_COMMAND} -E env PYTHONPATH=${ROCKET_PREFIX}/python
            ${Python3_EXECUTABLE} -m rocket AssetCompilationTool ${COMPILER_ARGUMENTS}
        DEPENDS ${COMPILER_DEPENDS}
        SOURCES ${ASSET_SOURCES}
        COMMENT "Compiling assets"
        VERBATIM
    )

    if(ARG_SCHEMA_TARGET)
        add_dependencies(${ARG_TARGET} ${ARG_SCHEMA_TARGET})
    endif()

    source_group(TREE "${ARG_SOURCE_DIR}" FILES ${ASSET_SOURCES})
    set_source_files_properties(${ASSET_SOURCES} PROPERTIES VS_TOOL_OVERRIDE "None")
endfunction()
