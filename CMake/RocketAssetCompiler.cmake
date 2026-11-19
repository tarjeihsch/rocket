function(rocket_compile_assets)
    cmake_parse_arguments(ARG "" "TARGET;PROGRAM;OUTPUT_DIR;CACHE_DIR;PLATFORM;SCHEMA_TARGET;SESSION_FILE" "MOUNTS;PLUGIN_DIRS" ${ARGN})

    get_filename_component(ROCKET_PREFIX "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)

    # Whether the configuration packs its assets. Dist cooks for shipping into the cache,
    # and packs what it cooked next to the output folder, as the one file it ships. The
    # program mounts what the configuration cooked by the same expression, so the two
    # cannot disagree, whatever configuration Rocket was built in.
    set(PACKAGE "$<CONFIG:Dist>")

    if(NOT ARG_PLATFORM)
        set(ARG_PLATFORM "$<IF:${PACKAGE},Windows-Vulkan-Shipping,Windows-Vulkan-Development>")
    endif()

    if(ARG_PROGRAM)
        target_compile_definitions(${ARG_PROGRAM} PRIVATE ROCKET_ASSET_PACKAGE=${PACKAGE})
    endif()

    set(COMPILER_ARGUMENTS
        --output "$<IF:${PACKAGE},${ARG_CACHE_DIR}/Cooked,${ARG_OUTPUT_DIR}>"
        --cache "${ARG_CACHE_DIR}"
        --target "${ARG_PLATFORM}"
    )
    set(COMPILER_DEPENDS "")
    set(ASSET_SOURCES "")

    # A mount is Name=Path, and its assets are cooked under Name/.
    foreach(MOUNT IN LISTS ARG_MOUNTS)
        if(NOT MOUNT MATCHES "^([^=]+)=(.+)$")
            message(FATAL_ERROR "${MOUNT} is not a mount of the form Name=Path")
        endif()

        file(GLOB_RECURSE MOUNT_SOURCES "${CMAKE_MATCH_2}/*")
        source_group(TREE "${CMAKE_MATCH_2}" PREFIX "${CMAKE_MATCH_1}" FILES ${MOUNT_SOURCES})

        list(APPEND ASSET_SOURCES ${MOUNT_SOURCES})
        list(APPEND COMPILER_ARGUMENTS --mount "${MOUNT}")
    endforeach()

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

    # The session runs the cook of the build again, watching, so it is the interpreter,
    # its PYTHONPATH and the arguments of the cook. A package has no session to hot reload.
    if(ARG_SESSION_FILE)
        list(JOIN COMPILER_ARGUMENTS "\n" SESSION_ARGUMENTS)
        file(GENERATE OUTPUT "${ARG_SESSION_FILE}" CONTENT "${Python3_EXECUTABLE}\n${ROCKET_PREFIX}/python\n${SESSION_ARGUMENTS}\n" CONDITION $<NOT:${PACKAGE}>)
    endif()

    add_custom_target(${ARG_TARGET} ALL
        COMMAND ${CMAKE_COMMAND} -E env PYTHONPATH=${ROCKET_PREFIX}/python
            ${Python3_EXECUTABLE} -m rocket AssetCompilationTool ${COMPILER_ARGUMENTS}
            "$<${PACKAGE}:--package$<SEMICOLON>${ARG_OUTPUT_DIR}.pak>"
        DEPENDS ${COMPILER_DEPENDS}
        SOURCES ${ASSET_SOURCES}
        COMMENT "Compiling assets"
        VERBATIM
        COMMAND_EXPAND_LISTS
    )

    if(ARG_SCHEMA_TARGET)
        add_dependencies(${ARG_TARGET} ${ARG_SCHEMA_TARGET})
    endif()

    set_source_files_properties(${ASSET_SOURCES} PROPERTIES VS_TOOL_OVERRIDE "None")
endfunction()
