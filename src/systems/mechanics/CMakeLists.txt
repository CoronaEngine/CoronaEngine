# ==============================================================================
# Mechanics System
# ==============================================================================

add_library(corona_mechanics_gpu OBJECT
    gpu_skinning.cpp gpu_collision.cpp gpu_broadphase.cpp
    gpu_rigid_integration.cpp gpu_contact_solver.cpp gpu_floor_sleep.cpp)
target_include_directories(corona_mechanics_gpu PUBLIC
    "${PROJECT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(corona_mechanics_gpu PUBLIC
    corona::engine::kernel corona-gpu-runtime corona::resource::manager)
target_compile_features(corona_mechanics_gpu PUBLIC cxx_std_20)
set_target_properties(corona_mechanics_gpu PROPERTIES POSITION_INDEPENDENT_CODE ON)

corona_add_system(mechanics
    SOURCES
        $<TARGET_OBJECTS:corona_mechanics_gpu>
        mechanics_system.cpp
        mesh_motion.cpp
        mechanics_lifecycle.cpp
        mechanics_ik.cpp
        gpu_skinning.h
        gpu_compute_pipeline.h
        gpu_repeated_kernel.h
        gpu_collision.h
        gpu_collision_math.h
        gpu_broadphase.h
        gpu_rigid_integration.h
        gpu_rigid_state.h
        gpu_contact_solver.h
        gpu_floor_sleep.h
        mechanics_internal.h
        ik_runtime.h
    DEPENDENCIES
        corona-gpu-runtime
        corona::resource::manager
)

include(precompile.cmake)
corona_embed_mechanics(corona_mechanics_system corona_mechanics_gpu)
