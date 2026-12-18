# ==============================================================================
# Network System
# ==============================================================================

corona_add_system(network
    SOURCES
        network_system.cpp
        peer_manager.cpp
        sync_engine.cpp
        sync_boundary.cpp
        discovery.cpp
            collaboration_state.cpp
    DEPENDENCIES
        corona-gpu-runtime
        enet
        nlohmann_json
        corona::resource::manager
)

if(WIN32)
    target_link_libraries(corona_network_system
        PUBLIC
            ws2_32
            winmm
    )
endif()
