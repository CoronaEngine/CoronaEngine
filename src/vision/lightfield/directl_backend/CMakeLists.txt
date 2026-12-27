if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "The DirectL native ROR adapter requires Windows x64 and MSVC")
endif()

get_filename_component(_lf_repo "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(CORONA_LF_CACHE "${_lf_repo}/.workspace/lf" CACHE PATH "Pinned light-field sources")
set(CORONA_DIRECTL_BUILD "${_lf_repo}/build/directl" CACHE PATH "Prepared DirectLStudio build")
set(_src "${CORONA_LF_CACHE}/DirectLStudio/src")
set(_lib "${CORONA_DIRECTL_BUILD}/lib")
foreach(_file IN ITEMS
        "${_src}/studio/render/RayTracingPass.cpp"
        "${CORONA_LF_CACHE}/deps/nlohmann_json/include/nlohmann/json.hpp"
        "${_lib}/DirectLRaster.lib" "${_lib}/zstd_static.lib")
    if(NOT EXISTS "${_file}")
        message(FATAL_ERROR "Missing ${_file}. Run python tools/lightfield/prepare.py build")
    endif()
endforeach()

add_library(corona_directl_backend STATIC
    directl_backend.cpp
    "${_src}/runtime/assets/GaussianScene.cpp"
    "${_src}/runtime/interlace/LightFieldCamera.cpp"
    "${_src}/studio/app/CameraController.cpp"
    "${_src}/studio/scene/SceneCameraPresets.cpp"
    "${_src}/studio/render/RayTracingPass.cpp")
set_target_properties(corona_directl_backend PROPERTIES UNITY_BUILD OFF)
target_compile_features(corona_directl_backend PUBLIC cxx_std_20)
target_compile_definitions(corona_directl_backend PRIVATE
    NOMINMAX WIN32_LEAN_AND_MEAN WINVER=0x0A00 _WIN32_WINNT=0x0A00 UNICODE _UNICODE)
target_compile_options(corona_directl_backend PRIVATE /utf-8 /fp:precise /EHsc)
target_include_directories(corona_directl_backend PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE
    "${_src}/runtime" "${_src}/runtime/include" "${_src}/studio"
    "${_src}/renderers/raster/include" "${_src}/renderers/raster/src"
    "${CORONA_LF_CACHE}/deps/nlohmann_json/include")
target_link_libraries(corona_directl_backend PRIVATE
    "${_lib}/DirectLRaster.lib" "${_lib}/zstd_static.lib"
    d3d12 dxgi dxguid bcrypt ole32 windowscodecs)
