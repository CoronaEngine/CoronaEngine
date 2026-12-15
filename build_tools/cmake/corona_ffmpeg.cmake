# =============================================================================
# FFmpeg integration
#
# FFmpeg is a pinned Windows binary SDK prepared by the dependency bootstrap
# under .workspace/cache/dependencies/ffmpeg. This module turns its components
# into imported targets and exposes corona::ffmpeg and runtime copy helpers.
# =============================================================================

include_guard(GLOBAL)

set(_CORONA_FFMPEG_COMPONENTS avutil avcodec avformat swscale swresample)
set(_corona_ffmpeg_targets)
set(_corona_ffmpeg_runtime_dlls)
set(_corona_ffmpeg_root
    "${PROJECT_SOURCE_DIR}/.workspace/cache/dependencies/ffmpeg/8.1.1/windows-x86_64")
set(CORONA_RESOURCE_HAVE_FFMPEG FALSE CACHE INTERNAL "FFmpeg targets are available" FORCE)

if(WIN32 AND EXISTS "${_corona_ffmpeg_root}/include/libavformat/avformat.h")
    foreach(_comp IN LISTS _CORONA_FFMPEG_COMPONENTS)
        file(GLOB _corona_dll
            "${_corona_ffmpeg_root}/bin/${_comp}.dll"
            "${_corona_ffmpeg_root}/bin/${_comp}-*.dll")
        if(NOT _corona_dll)
            list(APPEND _corona_ffmpeg_missing "${_comp}")
            continue()
        endif()
        list(GET _corona_dll 0 _corona_dll)
        add_library(ffmpeg::${_comp} SHARED IMPORTED GLOBAL)
        set_target_properties(ffmpeg::${_comp} PROPERTIES
            IMPORTED_LOCATION "${_corona_dll}"
            IMPORTED_IMPLIB "${_corona_ffmpeg_root}/lib/${_comp}.lib"
            INTERFACE_INCLUDE_DIRECTORIES "${_corona_ffmpeg_root}/include")
        list(APPEND _corona_ffmpeg_targets ffmpeg::${_comp})
        list(APPEND _corona_ffmpeg_runtime_dlls "${_corona_dll}")
    endforeach()
    list(REMOVE_DUPLICATES _corona_ffmpeg_runtime_dlls)
    foreach(_config IN ITEMS DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
        set(ffmpeg_BIN_DIRS_${_config} "${_corona_ffmpeg_root}/bin")
    endforeach()
endif()

if(NOT _corona_ffmpeg_targets OR _corona_ffmpeg_missing)
    message(WARNING
        "[FFmpeg] Missing pinned FFmpeg SDK components under ${_corona_ffmpeg_root}: "
        "${_corona_ffmpeg_missing}; video/audio import disabled")
else()
    set(CORONA_RESOURCE_HAVE_FFMPEG TRUE CACHE INTERNAL "FFmpeg targets are available" FORCE)
    add_library(corona_ffmpeg INTERFACE)
    add_library(corona::ffmpeg ALIAS corona_ffmpeg)
    target_link_libraries(corona_ffmpeg INTERFACE ${_corona_ffmpeg_targets})
endif()

set(CORONA_RESOURCE_FFMPEG_RUNTIME_DLLS
    "${_corona_ffmpeg_runtime_dlls}"
    CACHE INTERNAL "FFmpeg runtime DLLs" FORCE)

function(corona_resource_copy_runtime_dlls target_name)
    if(NOT WIN32 OR NOT CORONA_RESOURCE_HAVE_FFMPEG)
        return()
    endif()
    if(NOT TARGET ${target_name})
        message(FATAL_ERROR
            "corona_resource_copy_runtime_dlls: target '${target_name}' does not exist")
    endif()
    add_custom_command(TARGET ${target_name} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_RUNTIME_DLLS:${target_name}>"
            ${CORONA_RESOURCE_FFMPEG_RUNTIME_DLLS}
            "$<TARGET_FILE_DIR:${target_name}>"
        COMMAND_EXPAND_LISTS
        VERBATIM)
endfunction()

unset(_CORONA_FFMPEG_COMPONENTS)
unset(_corona_ffmpeg_targets)
unset(_corona_ffmpeg_runtime_dlls)
unset(_corona_ffmpeg_missing)
unset(_corona_ffmpeg_root)
unset(_corona_dll)
unset(_comp)
unset(_config)
