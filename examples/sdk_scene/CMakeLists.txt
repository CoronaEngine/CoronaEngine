# The scene SDK example: a consumer that includes only <corona/sdk/corona_sdk.h> and links only
# corona::sdk. It doubles as the packaging smoke test.
corona_add_example(
    NAME corona_sdk_scene
    SOURCES main.cpp
)

target_link_libraries(corona_sdk_scene PRIVATE corona::sdk)

# The SDK links the engine privately, so the runtime DLLs (FFmpeg, Vision, Horizon) are reached
# through the static chain rather than through this target's own imports.
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_scene)
endif()

add_test(NAME SdkSceneExample COMMAND corona_sdk_scene)
