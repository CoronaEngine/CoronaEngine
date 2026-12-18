# The scene SDK consumer: it includes only <CoronaEngine.h> and links only
# corona::sdk. It doubles as the packaging smoke test.
if(CORONA_SDK_SHARED)
    return()
endif()
corona_add_host_program(
    NAME corona_sdk_scene
    SOURCES main.cpp
    NO_EDITOR
)

target_link_libraries(corona_sdk_scene PRIVATE corona::sdk)

# The SDK links the engine privately, so the runtime DLLs (FFmpeg, Vision, Horizon) are reached
# through the static chain rather than through this target's own imports.
if(COMMAND corona_resource_copy_runtime_dlls)
    corona_resource_copy_runtime_dlls(corona_sdk_scene)
endif()

add_test(NAME SdkSceneExample COMMAND corona_sdk_scene)

# The model import lifecycle needs a real model; use the editor's wolf when the tree has it.
set(_corona_sdk_example_model "${PROJECT_SOURCE_DIR}/CoronaEditor/assets/wolf/fbx/Wolf.fbx")
if(EXISTS "${_corona_sdk_example_model}")
    add_test(NAME SdkSceneModelImport COMMAND corona_sdk_scene "${_corona_sdk_example_model}")
endif()
