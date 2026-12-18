# ==============================================================================
# Geometry System
# ==============================================================================

corona_add_system(geometry
    SOURCES
        geometry_system.cpp
        geometry_queries.cpp
        geometry_lod.cpp
        geometry_internal.h
        geometry_mesh_builder.cpp
        geometry_draw_buffers.cpp
        frustum.cpp
        actor_cache.cpp
    DEPENDENCIES
        corona-gpu-runtime
        corona::resource::manager
        nlohmann_json::nlohmann_json
)
