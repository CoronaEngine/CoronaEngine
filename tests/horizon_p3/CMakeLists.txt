corona_add_gpu_test(corona_compute_stage_tests test_compute_stages.cpp)
corona_use_stages(corona_compute_stage_tests display optics)
add_test(NAME ComputeStageTests COMMAND corona_compute_stage_tests)
corona_add_gpu_test(corona_ui_indexed_draw_tests ../systems/ui/test_ui_indexed_draw.cpp)
corona_use_stages(corona_ui_indexed_draw_tests ui)
add_test(NAME UiIndexedDrawTests COMMAND corona_ui_indexed_draw_tests)
corona_add_gpu_test(corona_follow_camera_tests test_follow_camera.cpp
    "${PROJECT_SOURCE_DIR}/src/systems/optics/follow_camera.cpp")
corona_use_stages(corona_follow_camera_tests follow optics)
add_test(NAME FollowCameraTests COMMAND corona_follow_camera_tests)
set_tests_properties(ComputeStageTests UiIndexedDrawTests FollowCameraTests PROPERTIES
    RUN_SERIAL TRUE TIMEOUT 120 FAIL_REGULAR_EXPRESSION "Validation Error|VUID-")

set(CORONA_RENDER_REFERENCE "" CACHE PATH "Frozen P0 root containing optics/run1 and ui/run1")
if(CORONA_RENDER_REFERENCE)
    function(corona_render_comparison name kind)
        set(target "corona_${kind}_baseline")
        add_test(NAME "${name}" COMMAND "${Python_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/compare.py" "${kind}" "$<TARGET_FILE:${target}>"
            "${CORONA_RENDER_REFERENCE}/${kind}/run1" "${CMAKE_CURRENT_BINARY_DIR}/results/$<CONFIG>")
        set_tests_properties("${name}" PROPERTIES RUN_SERIAL TRUE TIMEOUT 240
            WORKING_DIRECTORY "$<TARGET_FILE_DIR:${target}>" FAIL_REGULAR_EXPRESSION "Validation Error|VUID-")
    endfunction()
    include(../optics_baseline/attach.cmake)
    corona_render_comparison(OpticsBaselineTests optics)
    if(WIN32 AND CORONA_ENABLE_CEF)
        include(../ui_baseline/attach.cmake)
        corona_render_comparison(UiBaselineTests ui)
        add_test(NAME UiPopupRetirementTests COMMAND corona_ui_baseline
            "${CMAKE_CURRENT_BINARY_DIR}/popup/$<CONFIG>" --popup)
        set_tests_properties(UiPopupRetirementTests PROPERTIES RUN_SERIAL TRUE TIMEOUT 120
            WORKING_DIRECTORY "$<TARGET_FILE_DIR:corona_ui_baseline>"
            FAIL_REGULAR_EXPRESSION "Validation Error|VUID-")
        set_tests_properties(UiBaselineTests UiPopupRetirementTests PROPERTIES
            ENVIRONMENT "CORONA_CEF_ACCELERATED_OSR=gpu")
    endif()
endif()
corona_tests_use_local_temp()
