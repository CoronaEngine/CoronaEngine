# 端到端冒烟：浏览器 + 引擎 + 桥接层。手动运行，不进 ctest。
corona_add_host_program(NAME bridge_smoke SOURCES main.cpp NO_EDITOR)

target_include_directories(bridge_smoke
    PRIVATE ${PROJECT_SOURCE_DIR}/src/systems/ui
)

target_link_libraries(bridge_smoke PRIVATE
    corona::sdk_bridge
    corona_ui_system
    corona::engine
)

# CEF 运行时要和 exe 放在一起（与 ctest 里的 CEF 用例同样的处理）。
add_custom_command(TARGET bridge_smoke POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug/libcef.dll,${CEF_ROOT}/Release/libcef.dll>"
            "$<TARGET_FILE_DIR:bridge_smoke>/libcef.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug/chrome_elf.dll,${CEF_ROOT}/Release/chrome_elf.dll>"
            "$<TARGET_FILE_DIR:bridge_smoke>/chrome_elf.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<IF:$<CONFIG:Debug>,${CEF_ROOT}/Debug/v8_context_snapshot.bin,${CEF_ROOT}/Release/v8_context_snapshot.bin>"
            "$<TARGET_FILE_DIR:bridge_smoke>/v8_context_snapshot.bin"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CEF_RES_DIR}" "$<TARGET_FILE_DIR:bridge_smoke>"
    VERBATIM
)
