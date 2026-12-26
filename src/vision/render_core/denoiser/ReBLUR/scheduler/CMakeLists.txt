add_library(vision-reblur-scheduler STATIC
    src/InstanceImpl.cpp
    src/Reblur.cpp
    src/Timer.cpp
    src/Wrapper.cpp)

target_include_directories(vision-reblur-scheduler
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(vision-reblur-scheduler PRIVATE Horizon::ocarina-include Horizon::ocarina-math)
target_compile_definitions(vision-reblur-scheduler
    PUBLIC REBLUR_STATIC_LIBRARY
    PRIVATE REBLUR_NORMAL_ENCODING=2 REBLUR_ROUGHNESS_ENCODING=1)
set_target_properties(vision-reblur-scheduler PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED YES CXX_EXTENSIONS NO)

if(MSVC)
    # Match the reference 4.14.3 CPU build's compiler and floating-point mode.
    # Do not select AVX/FMA or fast math: constants are compared byte-for-byte.
    target_compile_options(vision-reblur-scheduler PRIVATE /GR /W4 /wd4324 /fp:precise)
    target_compile_definitions(vision-reblur-scheduler PRIVATE
        WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
        _UNICODE UNICODE _ENFORCE_MATCHING_ALLOCATORS=0)
endif()
