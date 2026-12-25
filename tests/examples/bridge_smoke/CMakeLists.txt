# 端到端冒烟：浏览器 + 引擎 + 桥接层。手动运行，不进 ctest。
corona_add_host_program(NAME bridge_smoke SOURCES main.cpp NO_EDITOR)
corona_install_cef_runtime(bridge_smoke)

target_include_directories(bridge_smoke PRIVATE
    ${PROJECT_SOURCE_DIR}/src/host/html ${CEF_INCLUDE_DIR} ${CEF_ROOT}
)

target_link_libraries(bridge_smoke PRIVATE
    corona::editor_reflection
    corona::sdk_full
    corona::html
    corona::engine
    Horizon::logging
)
