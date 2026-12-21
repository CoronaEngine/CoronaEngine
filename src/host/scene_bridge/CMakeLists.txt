# 把 SDK 的场景接口注册成 CEF 动态接口。单独成目标，避免 SDK 与 UI 互相依赖：
# ui 不认识 SDK，SDK 也不认识 CEF，桥接层同时链接两边。
add_library(corona_sdk_bridge STATIC
    sdk_bridge.cpp
    sdk_json.cpp
    sdk_json.h
    sdk_schema.h
)

add_library(corona::sdk_bridge ALIAS corona_sdk_bridge)

target_include_directories(corona_sdk_bridge
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/src
)

target_compile_features(corona_sdk_bridge PUBLIC cxx_std_20)

target_link_libraries(corona_sdk_bridge
    PUBLIC corona::sdk_full
    PRIVATE corona::dynamic_binding
            CoronaEngine
            nlohmann_json::nlohmann_json
)
