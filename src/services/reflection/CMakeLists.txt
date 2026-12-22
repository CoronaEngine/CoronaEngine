add_library(corona_reflection STATIC registry.cpp invocation.cpp api.cpp api_metadata.cpp)
add_library(corona::reflection ALIAS corona_reflection)
target_include_directories(corona_reflection PUBLIC "${PROJECT_SOURCE_DIR}/src" "${PROJECT_SOURCE_DIR}/include")
target_compile_features(corona_reflection PUBLIC cxx_std_20)
