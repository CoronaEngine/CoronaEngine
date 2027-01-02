# C ABI implementation objects. They are linked into the shared scene SDK and
# into the tree-internal C bridge/tests; the static C++ SDK does not embed them.
add_library(corona_c_api_objects OBJECT
    internal.cpp
    engine.cpp
)
target_include_directories(corona_c_api_objects PRIVATE
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src/sdk)
target_compile_features(corona_c_api_objects PRIVATE cxx_std_20)
target_link_libraries(corona_c_api_objects PRIVATE corona::vendor::ktm corona::reflection)
target_compile_definitions(corona_c_api_objects PRIVATE ABI_API_BUILD)
set_target_properties(corona_c_api_objects PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)
