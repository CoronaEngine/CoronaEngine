set(CORONA_ENGINE_KERNEL_SOURCE_FILES
    core/kernel_context.cpp
core/runtime_context.cpp
    event/event_stream.cpp
    system/frame_parallel.cpp
    system/frame_graph.cpp
    system/system_base.cpp
    system/system_manager.cpp
    system/systems_thread.cpp
)

set(CORONA_ENGINE_KERNEL_HEADER_FILES
    ${PROJECT_SOURCE_DIR}/src/concurrency/dispatch.h
    ${PROJECT_SOURCE_DIR}/src/kernel/state.h
    ${PROJECT_SOURCE_DIR}/src/concurrency/dispatch/inbox.h
    ${PROJECT_SOURCE_DIR}/src/kernel/execution/read_scope.h
    ${PROJECT_SOURCE_DIR}/src/kernel/entity_id.h
    ${PROJECT_SOURCE_DIR}/src/kernel/engine_events.h
    ${PROJECT_SOURCE_DIR}/src/concurrency/dispatch/task_completion.h
    ${PROJECT_SOURCE_DIR}/src/kernel/execution/state_channel.h
    ${PROJECT_SOURCE_DIR}/src/concurrency/dispatch/progress.h
    ${PROJECT_SOURCE_DIR}/src/kernel/execution/state_query.h
    ${PROJECT_SOURCE_DIR}/src/concurrency/dispatch/queue.h
    ${PROJECT_SOURCE_DIR}/src/kernel/command/snapshot_channel.h
    ${PROJECT_SOURCE_DIR}/src/kernel/command/thread_affinity.h
    ${PROJECT_SOURCE_DIR}/src/kernel/core/kernel_context.h
    ${PROJECT_SOURCE_DIR}/src/kernel/core/runtime_context.h
    ${PROJECT_SOURCE_DIR}/src/kernel/event/event_concepts.h
    ${PROJECT_SOURCE_DIR}/src/kernel/event/subscribers.h
    ${PROJECT_SOURCE_DIR}/src/kernel/event/i_event_stream.h
    ${PROJECT_SOURCE_DIR}/src/kernel/system/component_access.h
    ${PROJECT_SOURCE_DIR}/src/kernel/system/frame_parallel.h
    ${PROJECT_SOURCE_DIR}/src/kernel/system/frame_graph.h
    ${PROJECT_SOURCE_DIR}/src/kernel/system/i_system.h
    ${PROJECT_SOURCE_DIR}/src/kernel/system/i_system_context.h
    ${PROJECT_SOURCE_DIR}/src/kernel/system/i_system_manager.h
    ${PROJECT_SOURCE_DIR}/src/kernel/system/system_base.h
    ${PROJECT_SOURCE_DIR}/src/kernel/system/systems_thread.h
)

add_library(CoronaEngineKernel STATIC
    ${CORONA_ENGINE_KERNEL_SOURCE_FILES}
    ${CORONA_ENGINE_KERNEL_HEADER_FILES}
)

add_library(corona::engine::kernel ALIAS CoronaEngineKernel)

target_include_directories(CoronaEngineKernel
    PUBLIC
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src
)

target_link_libraries(CoronaEngineKernel
    PUBLIC
    corona-gpu-runtime
)

target_compile_features(CoronaEngineKernel PUBLIC cxx_std_20)
