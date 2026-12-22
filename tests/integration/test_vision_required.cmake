# Vision is required by Optics independently of the optional test targets.
# Run in the parent configure, where CMake can inspect the real build graph.
block()
    foreach(required_target IN ITEMS corona_optics_system vision-all_libs
            vision-base corona-hotfix-runtime
            corona-gpu-runtime Horizon::ocarina-dsl Horizon::ocarina-generator
            Horizon::ocarina-native Horizon::ocarina-include)
        if(NOT TARGET "${required_target}")
            message(FATAL_ERROR "Missing required Vision target: ${required_target}")
        endif()
    endforeach()

    get_target_property(runtime_type corona-hotfix-runtime TYPE)
    if(NOT runtime_type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "Vision hotfix runtime must have one shared owner")
    endif()
    get_target_property(gpu_type corona-gpu-runtime TYPE)
    if(NOT gpu_type STREQUAL "SHARED_LIBRARY")
        message(FATAL_ERROR "Vision and Engine must share one GPU runtime")
    endif()
    foreach(helper Horizon::hotfix-build-cmake Horizon::hotfix-process-windows
            Horizon::hotfix-process-posix Horizon::logging)
        if(TARGET "${helper}")
            get_target_property(helper_imported "${helper}" IMPORTED)
            get_target_property(helper_type "${helper}" TYPE)
            get_target_property(helper_pic "${helper}" POSITION_INDEPENDENT_CODE)
            if(NOT helper_imported AND helper_type STREQUAL "STATIC_LIBRARY" AND NOT helper_pic)
                message(FATAL_ERROR "Shared hotfix runtime requires PIC helper: ${helper}")
            endif()
        endif()
    endforeach()
    get_target_property(base_links vision-base LINK_LIBRARIES)
    if(NOT "corona-hotfix-runtime" IN_LIST base_links)
        message(FATAL_ERROR "Vision base must link the shared hotfix runtime")
    endif()
    # Upstream may define its static runtime, but production Vision must not
    # acquire a second singleton/registry copy through any linked dependency.
    get_property(vision_plugins GLOBAL PROPERTY CORONA_VISION_PLUGIN_TARGETS)
    get_property(hotfix_patches GLOBAL PROPERTY CORONA_HOTFIX_PATCH_TARGETS)
    set(pending_targets CoronaEngine vision-base corona_optics_system ${vision_plugins} ${hotfix_patches})
    set(checked_targets)
    while(pending_targets)
        list(POP_FRONT pending_targets linked_target)
        if(linked_target IN_LIST checked_targets)
            continue()
        endif()
        list(APPEND checked_targets "${linked_target}")
        # Patches store the original links until corona_finalize_hotfix().
        foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES CORONA_HOTFIX_LINK_LIBRARIES)
            if(linked_target STREQUAL "corona-gpu-runtime" AND property STREQUAL "LINK_LIBRARIES")
                # Only the GPU runtime may privately embed Horizon's static code.
                continue()
            endif()
            get_target_property(links "${linked_target}" "${property}")
            foreach(link IN LISTS links)
                if(link MATCHES "^[$]<LINK_ONLY:(.*)>$")
                    set(link "${CMAKE_MATCH_1}")
                endif()
                if(link MATCHES "Horizon::(Horizon|ocarina|ocarina-native|ocarina-dsl|ocarina-generator)([^A-Za-z0-9_-]|$)")
                    message(FATAL_ERROR "GPU runtime bypass: ${linked_target} -> ${link}")
                endif()
                if(link MATCHES "(^|[^A-Za-z0-9_-])Horizon::horizon-hotfix(-all)?([^A-Za-z0-9_-]|$)")
                    message(FATAL_ERROR "Vision must not link the upstream static hotfix runtime: ${linked_target} -> ${link}")
                endif()
                if(TARGET "${link}")
                    list(APPEND pending_targets "${link}")
                endif()
            endforeach()
        endforeach()
    endwhile()

    foreach(retired_target IN ITEMS vision-importer-json vision-importer-assimp
            vision-shape-model vision-gui vision-eval
            vision-pipeline-bake vision-uvunwrapper vision-uvunwrapper-xatlas
            vision-rasterizer vision-rasterizer-cpu vision-ext-xatlas xatlas
            vision-radiancecache vision-radiancecache-sharc
            vision-upsampler vision-upsampler-bilateral vision-lightsampler-bvh
            vision-sensor-pinhole vision-sensor-realistic
            vision-pipeline-customized vision-render_graph vision-pass
            vision-pass-integrate vision-pass-accumulate vision-pass-tonemapping
            vision-pass-gamma test-render_graph)
        if(TARGET "${retired_target}")
            message(FATAL_ERROR "Retired Vision target is still registered: ${retired_target}")
        endif()
    endforeach()

    get_target_property(optics_links corona_optics_system LINK_LIBRARIES)
    get_target_property(engine_links CoronaEngine LINK_LIBRARIES)
    get_target_property(plugin_links vision-plugins INTERFACE_LINK_LIBRARIES)
    if(NOT "vision-main" IN_LIST optics_links OR NOT "vision-plugins" IN_LIST engine_links OR
       NOT "vision-scene-plugins" IN_LIST plugin_links OR NOT "vision-integrator" IN_LIST plugin_links)
        message(FATAL_ERROR "Optics requires the Vision renderer and the engine must include all scene and integrator plugins")
    endif()
endblock()
