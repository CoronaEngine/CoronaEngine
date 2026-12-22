cmake_minimum_required(VERSION 4.0)
project(HorizonTimestampLayer LANGUAGES CXX)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR "Use an out-of-source build directory")
endif()
if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR CMAKE_SYSTEM_PROCESSOR MATCHES "[Aa][Rr][Mm]")
    message(FATAL_ERROR "The timestamp layer requires Windows x64")
endif()
find_path(VULKAN_HEADERS vulkan/vk_layer.h HINTS "$ENV{VULKAN_SDK}/Include" REQUIRED)

# All Vulkan calls dispatch through the next layer. No Vulkan loader import library.
add_library(p0_timestamp SHARED timestamp.cpp)
option(CE_PROFILE_PIPELINE_CREATION "Also identify compute pipeline startup costs by SPIR-V module" OFF)
if(CE_PROFILE_PIPELINE_CREATION)
    target_compile_definitions(p0_timestamp PRIVATE CE_PROFILE_PIPELINE_CREATION)
endif()
target_compile_features(p0_timestamp PRIVATE cxx_std_20)
target_include_directories(p0_timestamp PRIVATE "${VULKAN_HEADERS}")
target_compile_definitions(p0_timestamp PRIVATE _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    target_compile_options(p0_timestamp PRIVATE /utf-8 /W4)
endif()

# Keep the DLL next to its relative-path manifest even with multi-config generators.
set_target_properties(p0_timestamp PROPERTIES PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "$<1:${CMAKE_CURRENT_BINARY_DIR}/layer>")
configure_file(VkLayer_ce_p0_timestamp.json layer/VkLayer_ce_p0_timestamp.json COPYONLY)
foreach(script IN ITEMS gpu_time.py repeat.py)
    configure_file("${script}" "${script}" COPYONLY)
endforeach()
