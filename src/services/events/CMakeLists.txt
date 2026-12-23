add_library(corona_events STATIC dynamic_events.cpp)
add_library(corona::events ALIAS corona_events)
target_include_directories(corona_events PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_compile_features(corona_events PUBLIC cxx_std_20)
