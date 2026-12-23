cmake_minimum_required(VERSION 4.0)
# Also usable against an existing CoronaEngine Horizon package, without triggering
# the root bootstrap (which can update submodule checkouts).
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(CoronaPaperRendering LANGUAGES CXX)
    set(_standalone ON)
endif()
get_filename_component(_repo "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
if(_standalone)
    if(NOT CORONA_HORIZON_PACKAGE_DIR)
        set(CORONA_HORIZON_PACKAGE_DIR "${_repo}/.workspace/horizon-package/relwithdebinfo/prefix")
    endif()
    find_package(Horizon CONFIG REQUIRED PATHS "${CORONA_HORIZON_PACKAGE_DIR}" NO_DEFAULT_PATH)
    enable_testing()
    set(_gpu Horizon::Horizon)
else()
    set(_gpu corona-gpu-runtime)
endif()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(_standalone AND MSVC)
    # Keep Ninja header dependencies valid when Windows generates localized
    # /showIncludes output, just as in the CoronaEngine root build.
    set(Python_EXECUTABLE "${Python3_EXECUTABLE}")
    include("${_repo}/build_tools/cmake/corona_msvc_dependencies.cmake")
endif()
find_program(PAPER_SLANGC NAMES slangc
    HINTS "${corona_slang_ROOT}/bin" "${_repo}/.workspace/cache/dependencies/slang/2026.11/windows-x86_64/bin"
    REQUIRED)
set(CORONA_MOB_LUT "${CMAKE_CURRENT_SOURCE_DIR}/mob_2x.f32" CACHE FILEPATH "32x32x16 training output")
set(_embedded "${CMAKE_CURRENT_BINARY_DIR}/paper_shaders.inl")
add_custom_command(OUTPUT "${_embedded}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed.py"
            "${PAPER_SLANGC}" "${CORONA_MOB_LUT}" "${_embedded}"
    DEPENDS embed.py "${CORONA_MOB_LUT}" common.slang atmosphere.slang mob_fgsr.slang "${PAPER_SLANGC}"
    VERBATIM COMMENT "Compiling Hillaire and Mob-FGSR kernels for Horizon")
add_library(corona-paper-rendering STATIC rendering.cpp rendering.h "${_embedded}")
# A generated include also needs a file-level dependency. Do not rely on
# /showIncludes parsing to notice shader changes on localized MSVC hosts.
set_property(SOURCE rendering.cpp APPEND PROPERTY OBJECT_DEPENDS
    "${_embedded}" "${CMAKE_CURRENT_SOURCE_DIR}/rendering.h")
set_property(SOURCE demo.cpp APPEND PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/rendering.h" "${CMAKE_CURRENT_SOURCE_DIR}/settings.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/quality.h")
target_compile_features(corona-paper-rendering PUBLIC cxx_std_20)
target_include_directories(corona-paper-rendering PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/.."
                           PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(corona-paper-rendering PUBLIC ${_gpu})
target_compile_definitions(corona-paper-rendering PUBLIC CORONA_PAPER_RENDERING=1)

add_executable(corona_paper_demo demo.cpp)
target_link_libraries(corona_paper_demo PRIVATE corona-paper-rendering)
target_include_directories(corona_paper_demo PRIVATE "${_repo}/third_party/stb")
if(MSVC)
    target_compile_options(corona-paper-rendering PRIVATE /utf-8 /bigobj /permissive-)
    target_compile_options(corona_paper_demo PRIVATE /utf-8 /bigobj /permissive-)
endif()
if(_standalone)
    horizon_copy_runtime_dependencies(corona_paper_demo)
elseif(BUILD_CORONA_EXAMPLES)
    add_executable(corona_paper_scene scene.cpp)
    target_compile_features(corona_paper_scene PRIVATE cxx_std_20)
    target_link_libraries(corona_paper_scene PRIVATE corona::sdk_full vision-all_libs)
    # Use the host's deployed DLLs and Vision plugins, including optional
    # FFmpeg/Python/CEF imports of the full static scene SDK.
    set_target_properties(corona_paper_scene PROPERTIES
                          RUNTIME_OUTPUT_DIRECTORY "$<TARGET_FILE_DIR:corona_engine>")
    add_dependencies(corona_paper_scene corona_engine)
    if(MSVC)
        target_compile_options(corona_paper_scene PRIVATE /utf-8 /bigobj /permissive-)
    endif()
endif()
add_test(NAME paper_rendering_gpu COMMAND corona_paper_demo --test)
add_test(NAME paper_rendering_sequence
         COMMAND "${Python3_EXECUTABLE}" "${_repo}/tools/paper_rendering/check_sequence.py"
                 "$<TARGET_FILE:corona_paper_demo>")
set_tests_properties(paper_rendering_gpu paper_rendering_sequence PROPERTIES
                     RUN_SERIAL TRUE TIMEOUT 180 WORKING_DIRECTORY "$<TARGET_FILE_DIR:corona_paper_demo>")

# Optional slow, CPU-only physics check (no entry in the regular CTest suite).
find_package(Threads REQUIRED)
add_executable(corona_sky_reference EXCLUDE_FROM_ALL "${_repo}/tools/paper_rendering/sky_reference.cpp")
target_compile_features(corona_sky_reference PRIVATE cxx_std_20)
target_link_libraries(corona_sky_reference PRIVATE Threads::Threads)
