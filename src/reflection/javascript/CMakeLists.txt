# The script adapter only needs the public C ABI and structured host values.
add_library(corona_javascript_binding STATIC EXCLUDE_FROM_ALL reflection_binding.cpp)
add_library(corona::javascript_binding ALIAS corona_javascript_binding)
target_compile_features(corona_javascript_binding PUBLIC cxx_std_20)
target_include_directories(corona_javascript_binding PUBLIC "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
target_link_libraries(corona_javascript_binding PUBLIC nlohmann_json::nlohmann_json)
