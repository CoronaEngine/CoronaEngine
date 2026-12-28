cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(CoronaCoherentRaster LANGUAGES CXX CUDA)
endif()

find_package(CUDAToolkit REQUIRED)
add_library(corona-coherent-raster STATIC
    coherent_raster.h panel.cpp ply.cpp raster.cu projection.cuh tiles.cuh blend.cuh)
target_compile_features(corona-coherent-raster PUBLIC cxx_std_17 PRIVATE cuda_std_17)
target_include_directories(corona-coherent-raster PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(corona-coherent-raster PRIVATE CUDA::cudart_static)
set_target_properties(corona-coherent-raster PROPERTIES
    POSITION_INDEPENDENT_CODE ON CUDA_RUNTIME_LIBRARY Static UNITY_BUILD OFF)
if(MSVC)
    target_compile_options(corona-coherent-raster PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
        $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8,/Zc:preprocessor>)
endif()

function(coherent_raster_add_app target)
    set(app "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/app")
    add_executable(${target} ${ARGN} "${app}/main.cpp" "${app}/arguments.h" "${app}/viewer.h")
    target_link_libraries(${target} PRIVATE corona-coherent-raster)
    if(WIN32)
        target_sources(${target} PRIVATE "${app}/viewer.cpp")
        target_link_libraries(${target} PRIVATE user32 gdi32)
    endif()
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8)
    endif()
endfunction()

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    coherent_raster_add_app(corona_coherent_raster)
else()
    coherent_raster_add_app(corona_coherent_raster EXCLUDE_FROM_ALL)
endif()
