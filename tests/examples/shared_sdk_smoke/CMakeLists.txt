# SHARED SDK 最小复现：消费方只链接 corona::sdk，不链接 CoronaEngine。
if(CORONA_SDK_SHARED)
    return()
endif()
corona_add_host_program(NAME shared_sdk_smoke SOURCES main.cpp NO_EDITOR)

if(WIN32)
    target_link_libraries(shared_sdk_smoke PRIVATE corona::sdk dbghelp)
else()
    target_link_libraries(shared_sdk_smoke PRIVATE corona::sdk)
endif()

# SHARED 构建时把 SDK DLL 放到 exe 旁边；静态构建时这条命令对 .lib 无副作用。
# PDB 是 MSVC 的概念：ld64 / GNU ld 都不产生；而且只有 SHARED 构建才有 PDB，
# STATIC 库没有 TARGET_PDB_FILE，MSVC 会在生成阶段直接报表达式求值失败。
if(MSVC AND CORONA_SDK_SHARED)
    add_custom_command(TARGET shared_sdk_smoke POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_PDB_FILE:corona_sdk>"
                "$<TARGET_FILE_DIR:shared_sdk_smoke>/"
        VERBATIM
    )
endif()
add_custom_command(TARGET shared_sdk_smoke POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:corona_sdk>"
            "$<TARGET_FILE_DIR:shared_sdk_smoke>/"
    VERBATIM
)
