# The assets of a directory, laid out by their folders in an IDE and never built.
function(rocket_glob_assets OUT_VARIABLE DIRECTORY)
    file(GLOB_RECURSE ASSET_SOURCES "${DIRECTORY}/*")
    source_group(TREE "${DIRECTORY}" FILES ${ASSET_SOURCES})
    set_source_files_properties(${ASSET_SOURCES} PROPERTIES VS_TOOL_OVERRIDE "None")
    set(${OUT_VARIABLE} ${ASSET_SOURCES} PARENT_SCOPE)
endfunction()

# ASSETS is the directory of the assets the calling project owns, which the cook target shows.
# The other mounts are shown by the projects that own them. PROGRAM names each program that
# reads the cooked assets, such as a client and a server, so each mounts them the same way.
function(rocket_compile_assets)
    cmake_parse_arguments(ARG "" "TARGET;COMPILER;OUTPUT_DIR;CACHE_DIR;PLATFORM;SCHEMA_TARGET;SESSION_FILE;ASSETS" "PROGRAM;MOUNTS" ${ARGN})

    # The compiler target, built in the configuration being built. A project that cooks types of
    # its own passes a compiler program that links Rocket::AssetCompiler and registers them.
    if(NOT ARG_COMPILER)
        set(ARG_COMPILER RocketAssetCompilationTool)
    endif()

    set(COMPILER "$<TARGET_FILE:${ARG_COMPILER}>")

    # Whether the configuration packs its assets. Dist cooks for shipping into the cache,
    # and packs what it cooked next to the output folder, as the one file it ships. The
    # program mounts what the configuration cooked by the same expression, so the two
    # cannot disagree, whatever configuration Rocket was built in.
    set(PACKAGE "$<CONFIG:Dist>")

    if(NOT ARG_PLATFORM)
        if(RK_PLATFORM_WINDOWS)
            set(ARG_PLATFORM "$<IF:${PACKAGE},Windows-Vulkan-Shipping,Windows-Vulkan-Development>")
        elseif(RK_PLATFORM_LINUX)
            set(ARG_PLATFORM "$<IF:${PACKAGE},Linux-Vulkan-Shipping,Linux-Vulkan-Development>")
        endif()
    endif()

    foreach(PROGRAM IN LISTS ARG_PROGRAM)
        target_compile_definitions(${PROGRAM} PRIVATE ROCKET_ASSET_PACKAGE=${PACKAGE})
    endforeach()

    set(COMPILER_ARGUMENTS
        --output "$<IF:${PACKAGE},${ARG_CACHE_DIR}/Cooked,${ARG_OUTPUT_DIR}>"
        --cache "${ARG_CACHE_DIR}"
        --target "${ARG_PLATFORM}"
    )
    set(COMPILER_DEPENDS ${ARG_COMPILER})

    # A mount is Name=Path, and its assets are cooked under Name/.
    foreach(MOUNT IN LISTS ARG_MOUNTS)
        if(NOT MOUNT MATCHES "^([^=]+)=(.+)$")
            message(FATAL_ERROR "${MOUNT} is not a mount of the form Name=Path")
        endif()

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

    # The session runs the cook of the build again, watching, so it is the compiler and the
    # arguments of the cook. A package has no session to hot reload.
    if(ARG_SESSION_FILE)
        list(JOIN COMPILER_ARGUMENTS "\n" SESSION_ARGUMENTS)
        file(GENERATE OUTPUT "${ARG_SESSION_FILE}" CONTENT "${COMPILER}\n${SESSION_ARGUMENTS}\n" CONDITION $<NOT:${PACKAGE}>)
    endif()

    set(ASSET_SOURCES "")

    if(ARG_ASSETS)
        rocket_glob_assets(ASSET_SOURCES "${ARG_ASSETS}")
    endif()

    add_custom_target(${ARG_TARGET} ALL
        COMMAND "${COMPILER}" ${COMPILER_ARGUMENTS}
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

    if(ARG_ASSETS)
        set_target_properties(${ARG_TARGET} PROPERTIES FOLDER "Assets")
    endif()
endfunction()

# Shows the assets of a project that does not cook them itself, as Rocket's are cooked by the
# projects that mount them.
function(rocket_add_assets)
    cmake_parse_arguments(ARG "" "TARGET;DIRECTORY" "" ${ARGN})

    rocket_glob_assets(ASSET_SOURCES "${ARG_DIRECTORY}")
    add_custom_target(${ARG_TARGET} SOURCES ${ASSET_SOURCES})
    set_target_properties(${ARG_TARGET} PROPERTIES FOLDER "Assets")
endfunction()
