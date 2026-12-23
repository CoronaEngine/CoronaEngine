add_executable(corona_published_image_tests test_published_image.cpp
    ${PROJECT_SOURCE_DIR}/src/core/shared_data_hub.cpp)
target_link_libraries(corona_published_image_tests PRIVATE corona::system::display)
horizon_install_runtime_deps(corona_published_image_tests)
add_test(NAME PublishedImageTests COMMAND corona_published_image_tests)
set_tests_properties(PublishedImageTests PROPERTIES TIMEOUT 15)

# Surface completion is owned by Display, including on hosts without CEF.
add_executable(corona_ui_surface_lifecycle_tests ../ui/test_ui_surface_lifecycle.cpp)
target_link_libraries(corona_ui_surface_lifecycle_tests PRIVATE corona::system::display)
add_test(NAME UiSurfaceLifecycleTests COMMAND corona_ui_surface_lifecycle_tests)
