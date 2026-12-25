# Window observers and binding messages carry only values and weak handles.
# Neither the native shell nor the HTML service needs a graphics backend.
add_library(corona_window_protocol STATIC window/window_ticket.cpp)
target_include_directories(corona_window_protocol PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(corona_window_protocol PUBLIC cxx_std_20)

# The GPU-facing adapter is needed only by actual image consumers.
add_library(corona_image_reader STATIC image/image_reader.cpp)
target_include_directories(corona_image_reader PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_compile_features(corona_image_reader PUBLIC cxx_std_20)
target_link_libraries(corona_image_reader PUBLIC corona::engine::kernel corona-gpu-runtime corona::resource::manager)
