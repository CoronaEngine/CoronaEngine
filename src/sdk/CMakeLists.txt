# The scene SDK: public headers under include/corona/sdk, implementation here. The only
# public third-party dependency is ktm, the same math library the renderer uses.
add_library(corona_sdk STATIC
    types.cpp
)

add_library(corona::sdk ALIAS corona_sdk)

target_include_directories(corona_sdk PUBLIC
    ${PROJECT_SOURCE_DIR}/include
)

target_link_libraries(corona_sdk PUBLIC
    ktm::ktm
)

target_compile_features(corona_sdk PUBLIC cxx_std_20)

message(STATUS "[CoronaSDK] Scene SDK target configured")
