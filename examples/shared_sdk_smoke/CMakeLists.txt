# SHARED SDK 最小复现：消费方只链接 corona::sdk，不链接 CoronaEngine。
corona_add_example(NAME shared_sdk_smoke SOURCES main.cpp NO_EDITOR)

target_link_libraries(shared_sdk_smoke PRIVATE corona::sdk dbghelp)

# SHARED 构建时把 SDK DLL 放到 exe 旁边；静态构建时这条命令对 .lib 无副作用。
add_custom_command(TARGET shared_sdk_smoke POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_PDB_FILE:corona_sdk>"
            "$<TARGET_FILE_DIR:shared_sdk_smoke>/"
    VERBATIM
)
add_custom_command(TARGET shared_sdk_smoke POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:corona_sdk>"
            "$<TARGET_FILE_DIR:shared_sdk_smoke>/"
    VERBATIM
)
