# 运行时动态绑定的核心：值容器、参数校验、注册表。CEF 与 Python 都建在它之上。
add_library(corona_dynamic_binding STATIC
    dynamic_binding.cpp
)

add_library(corona::dynamic_binding ALIAS corona_dynamic_binding)

target_include_directories(corona_dynamic_binding
    PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
)

target_compile_features(corona_dynamic_binding PUBLIC cxx_std_20)
